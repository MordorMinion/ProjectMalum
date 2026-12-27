"""The clock chip of RK3588 boards (rtc_hym8563.hpp): dates of a century, and what a chip without power answers."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent


class RtcHym8563(unittest.TestCase):
    def test_dates_and_faults(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as directory:
            driver = Path(directory) / "driver"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(TESTS.parent / "malum-kext"),
                            str(TESTS / "rtc_hym8563_driver.cpp"), "-o", str(driver)], check=True)
            done = subprocess.run([str(driver)], capture_output=True, text=True)
            self.assertEqual((done.returncode, done.stdout), (0, "ok\n"))


if __name__ == "__main__":
    unittest.main()
