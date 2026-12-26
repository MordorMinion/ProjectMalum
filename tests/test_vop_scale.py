"""Scaled desktops of the RK3588's display (malum-kext/vop_scale.hpp, display_modes.hpp)."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class VopScale(unittest.TestCase):
    def test_driver(self):
        cxx = shutil.which("g++") or shutil.which("clang++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "driver"
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", str(ROOT / "malum-kext"), str(ROOT / "tests" / "vop_scale_driver.cpp"), "-o", str(exe)],
                           check=True)
            self.assertEqual(subprocess.run([exe], capture_output=True, text=True).stdout, "ok\n")


if __name__ == "__main__":
    unittest.main()
