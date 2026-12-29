"""What the 2D engine may be asked for (rga_rk3588.hpp)."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent


class RgaPicture(unittest.TestCase):
    def test_limits(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as directory:
            driver = Path(directory) / "driver"
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(TESTS.parent / "malum-kext"),
                            str(TESTS / "rga_picture_driver.cpp"), "-o", str(driver)], check=True)
            done = subprocess.run([str(driver)], capture_output=True, text=True, timeout=60)
            self.assertEqual((done.returncode, done.stdout.splitlines()[-1]), (0, "ok"), done.stdout)


if __name__ == "__main__":
    unittest.main()
