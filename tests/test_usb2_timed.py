"""Isochronous transfers of malum-usb2's EHCI driver, against a model of the controller (malum-usb2/tests/ehci_timed.c)."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

DIR = Path(__file__).resolve().parents[1] / "malum-usb2"


class Usb2Timed(unittest.TestCase):
    @unittest.skipUnless(shutil.which("gcc"), "needs gcc")
    def test_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            program = Path(tmp) / "timed"
            subprocess.run(["gcc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-o", program,
                            *(DIR / f for f in ("tests/ehci_timed.c", "hcd.c", "ehci.c"))], check=True)
            r = subprocess.run([program], capture_output=True, text=True, timeout=120)
        self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stderr[-3000:])


if __name__ == "__main__":
    unittest.main()
