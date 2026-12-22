"""bringup/net-boot/tftp_server.py: request parsing, and whole transfers with a client that loses packets."""
from __future__ import annotations

import importlib.util
import socket
import struct
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock

SPEC = importlib.util.spec_from_file_location(
    "tftp_server", Path(__file__).resolve().parents[1] / "bringup/net-boot/tftp_server.py")
tftp = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(tftp)


def request(name: str, *options: str) -> bytes:
    return struct.pack(">H", 1) + b"".join(f.encode() + b"\0" for f in (name, "octet", *options))


class Request(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(tftp.parse_request(request("a.img", "blksize", "1468")), ("a.img", {"blksize": 1468}))

    def test_refuses_others(self):
        for packet in (b"", request("../secret"), request("dir/file"), request(".hidden"), request("/etc/passwd"),
                       struct.pack(">H", 2) + b"a.img\0octet\0"):
            with self.subTest(packet=packet), self.assertRaises(ValueError):
                tftp.parse_request(packet)


class Transfer(unittest.TestCase):
    def test_lost_packets(self):
        """The last size needs more than 65535 blocks of 8 bytes, so block numbers wrap."""
        for size in (0, 511, 512, 100_000, 70_000 * 8):
            with self.subTest(size=size), tempfile.TemporaryDirectory() as tmp, \
                    mock.patch.object(tftp, "TIMEOUT_S", 0.05):
                self.transfer(Path(tmp) / "f", size)

    def transfer(self, path: Path, size: int) -> None:
        data = bytes(i * 31 % 251 for i in range(size))
        path.write_bytes(data)
        server, client = (socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(2))
        for sock in (server, client):
            sock.bind(("127.0.0.1", 0))
        server.connect(client.getsockname())
        client.connect(server.getsockname())
        options = {"blksize": 8 if size > 500_000 else 512, "windowsize": 16}
        sent = []
        thread = threading.Thread(target=lambda: sent.append(tftp.send_file(server, path, options)))
        thread.start()
        client.settimeout(5)
        got, expected, count, dropped = bytearray(), 1, 0, False
        self.assertEqual(struct.unpack_from(">H", client.recv(2048))[0], tftp.OACK)
        client.send(struct.pack(">HH", tftp.ACK, 0))
        while True:
            packet = client.recv(2048)
            number = struct.unpack_from(">H", packet, 2)[0]
            count += 1
            if count == 5 and not dropped:
                dropped = True
                continue
            if number != expected & 0xFFFF:
                client.send(struct.pack(">HH", tftp.ACK, (expected - 1) & 0xFFFF))
                continue
            got += packet[4:]
            expected += 1
            last = len(packet) - 4 < options["blksize"]
            if last or (expected - 1) % 16 == 0:
                client.send(struct.pack(">HH", tftp.ACK, number))
            if last:
                break
        thread.join(5)
        server.close()
        client.close()
        self.assertEqual(bytes(got), data)
        self.assertEqual(sent, [size])


if __name__ == "__main__":
    unittest.main()
