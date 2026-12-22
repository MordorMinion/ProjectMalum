#!/usr/bin/env python3
"""Forward a serial port (e.g. COM5) to serial_host.py on another machine.

    pip install pyserial
    python com_forward.py --port COM5 --host ADDRESS

Connects out to the host, so the PC opens no listening port. Both directions are forwarded unencrypted; the
key (asked for at start, or MALUM_SERIAL_KEY) only proves that this end may connect. Reconnects until Ctrl+C.
"""
import argparse
import getpass
import hashlib
import hmac
import os
import socket
import sys
import threading
import time

import serial

NONCE_BYTES = 32


def recv_exact(sock, size):
    data = b""
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise ConnectionError("the host closed the connection")
        data += chunk
    return data


def forward(port, sock):
    """Copy both ways until either side fails; raises the error."""
    stop, errors = threading.Event(), []

    def to_serial():
        try:
            while not stop.is_set():
                try:
                    data = sock.recv(4096)
                except socket.timeout:
                    continue
                if not data:
                    raise ConnectionError("the host closed the connection")
                port.write(data)
        except (OSError, ValueError) as e:  # serial.SerialException is an OSError
            errors.append(e)
        finally:
            stop.set()

    sock.settimeout(0.5)
    writer = threading.Thread(target=to_serial, daemon=True)
    writer.start()
    try:
        while not stop.is_set():
            data = port.read(max(1, port.in_waiting))
            if data:
                sock.sendall(data)
    finally:
        stop.set()
        writer.join(2)
    raise errors[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", required=True, help="serial port, e.g. COM5")
    ap.add_argument("--baud", type=int, default=1_500_000)
    ap.add_argument("--host", required=True, help="address of the machine running serial_host.py")
    ap.add_argument("--tcp-port", type=int, default=5515)
    args = ap.parse_args()
    if not hasattr(serial, "Serial"):
        found = getattr(serial, "__file__", None) or list(getattr(serial, "__path__", []))
        sys.exit(f"'import serial' found {found}, which is not pyserial")
    key = (os.environ.get("MALUM_SERIAL_KEY") or getpass.getpass("Key (not shown): ")).strip().encode()
    if not key:
        sys.exit("no key given")
    while True:
        try:
            with serial.Serial(args.port, args.baud, timeout=0.05, write_timeout=5) as port:
                if hasattr(port, "set_buffer_size"):  # Windows: the default 4 KiB overflows at this speed
                    port.set_buffer_size(rx_size=1 << 20)
                with socket.create_connection((args.host, args.tcp_port), timeout=10) as sock:
                    sock.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
                    sock.sendall(hmac.new(key, recv_exact(sock, NONCE_BYTES), hashlib.sha256).digest())
                    if recv_exact(sock, 1) != b"+":
                        sys.exit("the host rejected the key")
                    print(f"forwarding {args.port} at {args.baud} baud to {args.host}; Ctrl+C stops", flush=True)
                    forward(port, sock)
        except (OSError, ValueError) as e:
            print(f"{e}; retrying in 3 s", flush=True)
            time.sleep(3)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
