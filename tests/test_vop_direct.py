"""The rows and pages of a picture that is shown without a copy (vop_direct.hpp)."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent


class VopDirect(unittest.TestCase):
    def test_band(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as directory:
            driver = Path(directory) / "driver"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(TESTS.parent / "malum-kext"),
                            str(TESTS / "vop_direct_driver.cpp"), "-o", str(driver)], check=True)
            done = subprocess.run([str(driver)], capture_output=True, text=True)
            self.assertEqual((done.returncode, done.stdout), (0, "ok\n"))


if __name__ == "__main__":
    unittest.main()
