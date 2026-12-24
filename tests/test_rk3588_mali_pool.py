#!/usr/bin/env python3
"""malum-kext/mali_pool.cpp: pieces of the GPU's memory never overlap, are found again, and small ones do not divide the
room for large ones."""
from __future__ import annotations

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
KEXT = REPO_ROOT / "malum-kext"


class TestMaliPool(unittest.TestCase):
    def test_pool(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if cxx is None:
            self.skipTest("no C++ compiler (clang++ or g++)")
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([sys.executable, str(KEXT / "gen_vma2_kpi.py"), "--synthetic", "--out-dir", tmp], check=True,
                           capture_output=True)
            exe = str(Path(tmp) / "mali_pool")
            command = [cxx, "-std=c++20", "-O1", "-DMALUM_HOST_TEST", "-Wall", "-Wextra", "-Werror", "-I", str(KEXT),
                       "-I", tmp, str(REPO_ROOT / "tests" / "mali_pool_driver.cpp"), str(KEXT / "mali_pool.cpp"), "-o", exe]
            subprocess.run(command, check=True)
            done = subprocess.run([exe], capture_output=True, text=True, check=False)
            self.assertEqual((done.returncode, done.stdout), (0, ""))


if __name__ == "__main__":
    unittest.main()
