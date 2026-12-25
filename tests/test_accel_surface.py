#!/usr/bin/env python3
"""Host test for the table of OpenGL's window surfaces (malum-kext/accel_surface.hpp)."""
from __future__ import annotations

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestAccelSurface(unittest.TestCase):
    def test_table(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if cxx is None:
            self.skipTest("no C++ compiler (clang++ or g++)")
        with tempfile.TemporaryDirectory() as directory:
            exe = Path(directory) / "accel_surface_driver"
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(KEXT),
                            str(TESTS / "accel_surface_driver.cpp"), "-o", str(exe)], check=True)
            done = subprocess.run([str(exe)], capture_output=True, text=True, check=False)
        self.assertEqual((done.returncode, done.stdout), (0, ""))


if __name__ == "__main__":
    unittest.main()
