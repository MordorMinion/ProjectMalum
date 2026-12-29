"""Programs, their memory and their jobs at the video decoder: rk3588_vdec_space.hpp and rk3588_vdec_jobs.hpp."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRIVERS = ROOT / "malum-kext"


class Jobs(unittest.TestCase):
    def test_with_a_decoder_that_walks_the_tables(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as directory:
            driver = Path(directory) / "driver"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=undefined", "-I", DRIVERS, ROOT / "tests/rk3588_vdec_jobs_driver.cpp", "-o", driver], check=True)
            done = subprocess.run([driver], capture_output=True, text=True, timeout=120)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            self.assertRegex(done.stdout, r"^\d+ checks, 0 failed\n$")

    def test_the_interface_is_plain_c(self) -> None:
        cc = shutil.which("clang") or shutil.which("gcc")
        if not cc:
            self.skipTest("no host C compiler")
        subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsyntax-only", "-I", DRIVERS, "-x", "c", "-"],
                       input='#include "rk3588_vdec_uapi.h"\n', text=True, check=True)


if __name__ == "__main__":
    unittest.main()
