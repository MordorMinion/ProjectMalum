#!/usr/bin/env python3
"""Receive the serial port forwarded by com_forward.py: log it, and send it input.

    serial_host.py listen --key-file KEY --log console.log [--bind ADDRESS]
    printf 'version\\r' | serial_host.py send

`listen` accepts one forwarder at a time, checks its key (HMAC-SHA256 over a random nonce) and appends the raw
bytes to the log. `send` passes standard input to it through a Unix socket that only this user can open.
"""
import argparse
import hashlib
import hmac
import os
import secrets
import selectors
import socket
import sys
import time
from pathlib import Path

NONCE_BYTES = 32
MIN_KEY_BYTES = 16
DEFAULT_CONTROL = Path(f"/tmp/malum-serial-{os.getuid()}.sock")


def authenticate(conn: socket.socket, key: bytes) -> bool:
    conn.settimeout(5)
    nonce = secrets.token_bytes(NONCE_BYTES)
    try:
        conn.sendall(nonce)
        reply = b""
        while len(reply) < hashlib.sha256().digest_size:
            chunk = conn.recv(hashlib.sha256().digest_size - len(reply))
            if not chunk:
                return False
            reply += chunk
        ok = hmac.compare_digest(reply, hmac.new(key, nonce, hashlib.sha256).digest())
        conn.sendall(b"+" if ok else b"-")
        return ok
    except OSError:
        return False


def listen(args: argparse.Namespace) -> None:
    key = args.key_file.read_bytes().strip()
    if len(key) < MIN_KEY_BYTES:
        raise SystemExit(f"{args.key_file}: the key must have at least {MIN_KEY_BYTES} bytes")
    server = socket.create_server((args.bind, args.tcp_port))
    args.control.unlink(missing_ok=True)
    control = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    old_umask = os.umask(0o177)
    try:
        control.bind(str(args.control))
    finally:
        os.umask(old_umask)
    sel = selectors.DefaultSelector()
    sel.register(server, selectors.EVENT_READ)
    sel.register(control, selectors.EVENT_READ)
    peer: socket.socket | None = None

    def note(text: str) -> None:
        print(f"{time.strftime('%H:%M:%S')} {text}", flush=True)

    def drop(reason: str) -> None:
        nonlocal peer
        if peer is not None:
            sel.unregister(peer)
            peer.close()
            peer = None
            note(f"forwarder disconnected: {reason}")

    note(f"listening on {args.bind}:{args.tcp_port}")
    with args.log.open("ab", buffering=0) as log:
        while True:
            for event, _ in sel.select():
                if event.fileobj is server:
                    conn, address = server.accept()
                    if not authenticate(conn, key):
                        note(f"rejected {address[0]}: wrong key")
                        conn.close()
                        continue
                    drop("replaced by a new connection")
                    conn.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
                    peer = conn
                    sel.register(peer, selectors.EVENT_READ)
                    note(f"forwarder connected from {address[0]}")
                elif event.fileobj is control:
                    data = control.recv(65536)
                    if peer is None:
                        note(f"dropped {len(data)} bytes of input: no forwarder")
                        continue
                    try:
                        peer.sendall(data)
                    except OSError as e:
                        drop(str(e))
                elif event.fileobj is peer:
                    try:
                        data = peer.recv(65536)
                    except OSError as e:
                        drop(str(e))
                        continue
                    if data:
                        log.write(data)
                    else:
                        drop("closed")


def send(args: argparse.Namespace) -> None:
    data = sys.stdin.buffer.read()
    with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as sock:
        try:
            sock.connect(str(args.control))
        except OSError as e:
            raise SystemExit(f"{args.control}: {e.strerror} (is `listen` running?)")
        size = 4 if args.slow else 4096
        for i in range(0, len(data), size):
            sock.send(data[i:i + size])
            if args.slow:
                time.sleep(0.02)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="command", required=True)
    p = sub.add_parser("listen")
    p.add_argument("--key-file", type=Path, required=True)
    p.add_argument("--log", type=Path, required=True)
    p.add_argument("--bind", default="127.0.0.1", help="address to listen on (default: this machine only)")
    p.add_argument("--tcp-port", type=int, default=5515)
    p.set_defaults(run=listen)
    s = sub.add_parser("send")
    s.add_argument("--slow", action="store_true",
                   help="send 4 bytes every 20 ms: the kernel's console drops input that arrives faster than it reads")
    s.set_defaults(run=send)
    for x in (p, s):
        x.add_argument("--control", type=Path, default=DEFAULT_CONTROL)
    args = ap.parse_args()
    args.run(args)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
