"""The DMA programs of the RK3588's HDMI sound (malum-kext/pl330_ring.hpp), run in a model of the PL330."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CXX = shutil.which("clang++") or shutil.which("g++")


@unittest.skipUnless(CXX, "no C++ compiler")
class Pl330RingTest(unittest.TestCase):
    def test_programs(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "pl330"
            subprocess.run([CXX, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined",
                            "-I", ROOT / "malum-kext", ROOT / "tests/pl330_ring_driver.cpp", "-o", exe], check=True)
            out = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual((out.returncode, out.stdout), (0, "ok\n"), out.stdout + out.stderr)


if __name__ == "__main__":
    unittest.main()
