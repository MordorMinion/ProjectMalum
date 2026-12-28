"""How the graphics daemon keeps Apple's pictures with an extended range (malum-metal/rwa/xr10.h)."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent


class Xr10(unittest.TestCase):
    def test_values(self) -> None:
        cc = shutil.which("clang") or shutil.which("gcc")
        if not cc:
            raise unittest.SkipTest("no host C compiler")
        with tempfile.TemporaryDirectory() as directory:
            driver = Path(directory) / "driver"
            subprocess.run([cc, "-Wall", "-Wextra", "-Werror", "-I", str(TESTS.parent / "malum-metal" / "rwa"),
                            str(TESTS / "xr10_driver.c"), "-o", str(driver)], check=True)
            done = subprocess.run([str(driver)], capture_output=True, text=True)
            self.assertEqual((done.returncode, done.stdout), (0, "ok\n"))


if __name__ == "__main__":
    unittest.main()
