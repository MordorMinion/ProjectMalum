# SPDX-License-Identifier: MIT
"""The clean-room headers for power, clocks, resets and the memory unit, with the tests that their writers delivered (docs/rk3588/clean-room/)."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class CleanRoom(unittest.TestCase):
    def run_test(self, name: str) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as directory:
            driver = Path(directory) / "driver"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "malum-kext", ROOT / "tests" / name,
                            "-o", driver], check=True)
            done = subprocess.run([driver], capture_output=True, text=True, timeout=60)
            self.assertEqual(done.returncode, 0, done.stdout)
            self.assertRegex(done.stdout, r"^\d+ checks, 0 failed\n$")

    def test_video_decoder(self) -> None:
        self.run_test("rk3588_vdec_test.cpp")

    def test_av1_decoder_and_2d_engine(self) -> None:
        self.run_test("rk3588_picture_test.cpp")

    def test_sound(self) -> None:
        self.run_test("rk3588_sound_test.cpp")


if __name__ == "__main__":
    unittest.main()
