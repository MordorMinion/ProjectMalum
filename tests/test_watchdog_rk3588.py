# SPDX-License-Identifier: MIT
"""malum-kext/watchdog_rk3588.hpp: how the RK3588's watchdog is started, and that the board's scripts ask for it."""
from __future__ import annotations

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class Watchdog(unittest.TestCase):
    def test_start(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as directory:
            driver = Path(directory) / "driver"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "malum-kext",
                            ROOT / "tests/watchdog_rk3588_driver.cpp", "-o", driver], check=True)
            done = subprocess.run([driver], capture_output=True, text=True, timeout=30)
            self.assertEqual((done.returncode, done.stdout), (0, ""))

    def test_the_boards_ask_for_it(self) -> None:
        for script in (ROOT / "boards/rk3588-common").glob("*_5*_plus.sh"):
            with self.subTest(script=script.name):
                self.assertIn(" malum_watchdog=1\n", script.read_text())


if __name__ == "__main__":
    unittest.main()
