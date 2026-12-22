#!/usr/bin/env python3
"""Read-only TFTP server for loading images from U-Boot (`tftpboot`), one transfer at a time.

    tftp_server.py --root build/tftp --client BOARD_ADDRESS [--bind ADDRESS]

Serves only plain file names in --root, and only to --client. Supports the blksize, tsize and windowsize options
(RFC 2348, 2349, 7440); U-Boot asks for a window with `setenv tftpwindowsize 32`. TFTP has no authentication
or encryption: use it on a trusted LAN, and only while loading.
"""
from __future__ import annotations

import argparse
import re
import socket
import struct
import sys
import time
from pathlib import Path

RRQ, DATA, ACK, ERROR, OACK = 1, 3, 4, 5, 6
NAME = re.compile(r"[A-Za-z0-9_][A-Za-z0-9._-]*")
RETRIES, TIMEOUT_S, QUIET_S = 8, 1.0, 0.01


def parse_request(packet: bytes) -> tuple[str, dict[str, int]]:
    """(file name, numeric options) of a read request; raises ValueError for anything else."""
    if len(packet) < 4 or struct.unpack_from(">H", packet)[0] != RRQ or not packet.endswith(b"\0"):
        raise ValueError("not a read request")
    fields = [f.decode("ascii") for f in packet[2:-1].split(b"\0")]
    if len(fields) < 2 or fields[1].lower() != "octet" or not NAME.fullmatch(fields[0]):
        raise ValueError("bad file name or mode")
    options = {k.lower(): int(v) for k, v in zip(fields[2::2], fields[3::2], strict=False) if v.isdigit()}
    return fields[0], options


def negotiate(options: dict[str, int], size: int) -> tuple[int, int, bytes]:
    """(block size, window, OACK packet or b"")."""
    reply, block, window = {}, 512, 1
    if 8 <= options.get("blksize", 0) <= 65464:
        block = reply["blksize"] = min(options["blksize"], 1468)  # no IP fragments
    if 1 <= options.get("windowsize", 0) <= 65535:
        window = reply["windowsize"] = min(options["windowsize"], 64)
    if "tsize" in options:
        reply["tsize"] = size
    if 1 <= options.get("timeout", 0) <= 255:
        reply["timeout"] = options["timeout"]
    body = b"".join(k.encode() + b"\0" + str(v).encode() + b"\0" for k, v in reply.items())
    return block, window, struct.pack(">H", OACK) + body if reply else b""


def send_file(sock: socket.socket, path: Path, options: dict[str, int]) -> int:
    """Send path over a connected socket; returns the bytes sent. Raises OSError if the client stops answering."""
    size = path.stat().st_size
    block, window, oack = negotiate(options, size)
    last = size // block + 1  # the last block is short, possibly empty
    sock.settimeout(TIMEOUT_S)

    def wait_ack(low: int, high: int) -> int | None:
        """The highest acknowledged block in low..high, from its 16-bit number; None after a timeout."""
        try:
            while True:
                packet = sock.recv(1024)
                opcode, number = struct.unpack_from(">HH", packet.ljust(4, b"\0"))
                if opcode == ERROR:
                    raise ConnectionError(f"client error {number}: {packet[4:].rstrip(bytes(1)).decode(errors='replace')}")
                if opcode == ACK:
                    ack = low + ((number - low) & 0xFFFF)
                    if ack <= high:
                        return ack
        except TimeoutError:
            return None

    if oack:
        for _ in range(RETRIES):
            sock.send(oack)
            if wait_ack(0, 0) == 0:
                break
        else:
            raise TimeoutError("no answer to the options")
    acked = failures = 0
    with path.open("rb") as f:
        while acked < last:
            f.seek(acked * block)
            end = min(acked + window, last)
            for number in range(acked + 1, end + 1):
                sock.send(struct.pack(">HH", DATA, number & 0xFFFF) + f.read(block))
            ack = wait_ack(acked, end)
            if ack is not None and ack < end:
                # A block was lost, and the client may answer each later block of the window with the same number.
                # Take all those answers before sending again; one resend per answer would multiply.
                sock.settimeout(QUIET_S)
                while (more := wait_ack(ack, end)) is not None:
                    ack = more
                sock.settimeout(TIMEOUT_S)
            if ack is None or ack == acked:
                failures += 1
                if failures > RETRIES:
                    raise TimeoutError(f"no progress after block {acked}")
            else:
                acked, failures = ack, 0
    return size


def serve(root: Path, bind: str, port: int, client: str) -> None:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as server:
        server.bind((bind, port))
        print(f"serving {root} to {client} on {bind}:{server.getsockname()[1]}", flush=True)
        while True:
            packet, address = server.recvfrom(2048)
            if address[0] != client:
                continue
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
                sock.bind((bind, 0))
                sock.connect(address)
                try:
                    name, options = parse_request(packet)
                    path = root / name
                    if path.is_symlink() or not path.is_file():
                        raise ValueError(f"no file {name}")
                    start = time.monotonic()
                    size = send_file(sock, path, options)
                    seconds = max(time.monotonic() - start, 1e-3)
                    print(f"{name}: {size} bytes in {seconds:.1f} s ({size / seconds / 2**20:.1f} MiB/s)", flush=True)
                except (ValueError, UnicodeDecodeError) as e:
                    sock.send(struct.pack(">HH", ERROR, 1) + b"refused\0")
                    print(f"refused: {e}", flush=True)
                except OSError as e:
                    print(f"transfer failed: {e}", flush=True)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", type=Path, required=True)
    ap.add_argument("--client", required=True, help="the only address that is answered")
    ap.add_argument("--bind", default="127.0.0.1", help="address to listen on (default: this machine only)")
    ap.add_argument("--port", type=int, default=69)
    args = ap.parse_args()
    if not args.root.is_dir():
        sys.exit(f"{args.root} is not a directory")
    serve(args.root, args.bind, args.port, args.client)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
