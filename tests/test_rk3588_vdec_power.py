"""rk3588_iommu.hpp and rk3588_vdec_power.hpp with the test that their writer delivered (docs/rk3588/clean-room/video-decoder.md)."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class CleanRoom(unittest.TestCase):
    def test_as_delivered(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as directory:
            driver = Path(directory) / "driver"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "malum-kext", ROOT / "tests/rk3588_vdec_test.cpp",
                            "-o", driver], check=True)
            done = subprocess.run([driver], capture_output=True, text=True, timeout=60)
            self.assertEqual(done.returncode, 0, done.stdout)
            self.assertRegex(done.stdout, r"^\d+ checks, 0 failed\n$")


if __name__ == "__main__":
    unittest.main()
