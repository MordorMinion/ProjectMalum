#!/usr/bin/env python3
"""bringup/serial-bridge: both directions through a pseudo-terminal, a wrong key, and a host restart."""
from __future__ import annotations

import importlib.util
import os
import pty
import select
import socket
import subprocess
import sys
import tempfile
import time
import tty
import unittest
from pathlib import Path

BRIDGE = Path(__file__).resolve().parent.parent / "bringup" / "serial-bridge"
KEY = "k" * 32


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


@unittest.skipUnless(importlib.util.find_spec("serial"), "needs pyserial")
class Bridge(unittest.TestCase):
    def setUp(self):
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.dir = Path(td.name)
        (self.dir / "key").write_text(KEY + "\n")
        self.log, self.control, self.port = self.dir / "console.log", self.dir / "ctl", free_port()
        self.board, slave = pty.openpty()
        tty.setraw(slave)
        self.tty = os.ttyname(slave)
        self.addCleanup(os.close, self.board)
        self.addCleanup(os.close, slave)

    def start(self, *cmd: str, **env: str) -> subprocess.Popen:
        proc = subprocess.Popen([sys.executable, *cmd], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                env={**os.environ, **env})
        self.addCleanup(proc.stdout.close)
        self.addCleanup(proc.wait)
        self.addCleanup(proc.kill)
        return proc

    def host(self) -> subprocess.Popen:
        proc = self.start(str(BRIDGE / "serial_host.py"), "listen", "--key-file", str(self.dir / "key"), "--log",
                          str(self.log), "--tcp-port", str(self.port), "--control", str(self.control))
        self.assertIn("listening", proc.stdout.readline())
        return proc

    def forwarder(self, key: str = KEY) -> subprocess.Popen:
        return self.start(str(BRIDGE / "com_forward.py"), "--port", self.tty, "--baud", "115200", "--host",
                          "127.0.0.1", "--tcp-port", str(self.port), MALUM_SERIAL_KEY=key)

    def wait_log(self, want: bytes) -> None:
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            if self.log.exists() and self.log.read_bytes().endswith(want):
                return
            time.sleep(0.05)
        self.fail(f"log does not end with {want[-40:]!r}")

    def test_both_directions_and_host_restart(self):
        host = self.host()
        fwd = self.forwarder()
        self.assertIn("forwarding", fwd.stdout.readline())
        data = bytes(range(256)) * 64  # all byte values: nothing may be translated
        for i in range(0, len(data), 1024):
            os.write(self.board, data[i:i + 1024])
        self.wait_log(data)
        self.assertEqual(self.log.read_bytes(), data)
        subprocess.run([sys.executable, str(BRIDGE / "serial_host.py"), "send", "--control", str(self.control)],
                       input=b"version\r", check=True)
        self.assertTrue(select.select([self.board], [], [], 5)[0])
        self.assertEqual(os.read(self.board, 100), b"version\r")
        subprocess.run([sys.executable, str(BRIDGE / "serial_host.py"), "send", "--slow", "--control",
                        str(self.control)], input=b"0123456789", check=True)
        got = b""
        while len(got) < 10 and select.select([self.board], [], [], 5)[0]:
            got += os.read(self.board, 100)
        self.assertEqual(got, b"0123456789")
        self.assertEqual(self.control.stat().st_mode & 0o777, 0o600)
        host.kill()
        host.wait()
        self.assertIn("retrying", fwd.stdout.readline())
        self.host()
        while "forwarding" not in fwd.stdout.readline():
            self.assertIsNone(fwd.poll())
        os.write(self.board, b"again")
        self.wait_log(b"again")

    def test_wrong_key_is_rejected(self):
        host = self.host()
        fwd = self.forwarder("wrong" * 8)
        self.assertIn("rejected the key", fwd.communicate(timeout=15)[0])
        self.assertNotEqual(fwd.returncode, 0)
        self.assertIn("rejected 127.0.0.1", host.stdout.readline())


if __name__ == "__main__":
    unittest.main()
