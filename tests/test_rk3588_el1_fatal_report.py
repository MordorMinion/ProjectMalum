#!/usr/bin/env python3
"""boards/rk3588-common/el1_fatal_report.py: the patch on the real image (with the M0 kernel).

With MALUM_SLOW_TESTS=1 and the M0 inputs, also boots QEMU with the kernel on the A76 MPIDRs and two injected
undefined instructions: one in the kernel's cold-boot C code, one in the SP0 synchronous vector, which runs on
SP_EL1. The second fault reaches the kernel's no-cpu-data handler, whose hvc must make the stub print the EL1
fault registers (about 30 s)."""
from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "boards" / "rk3588-common"))
import el1_fatal_report as f  # noqa: E402
import pack_rk3588 as pack  # noqa: E402

KC_IMG = pack.harness.KC_IMG
SLOW = os.environ.get("MALUM_SLOW_TESTS") == "1"
COLD_BOOT_C_VA = 0xFFFF_FE00_0A09_E744  # called from the start code after the MMU is on, TPIDR_EL1 = 0
SP0_SYNC_VECTOR_VA = 0xFFFF_FE00_09EC_D6FC  # second instruction of the SP0 synchronous vector (on SP_EL1)


@unittest.skipUnless(KC_IMG.is_file(), f"needs the M0 kernel {KC_IMG}")
class OnTheKernel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.image = KC_IMG.read_bytes()
        cls.patched = f.patch_image(cls.image)

    def test_only_the_wfe_changes(self):
        diff = [i for i in range(0, len(self.image), 4) if self.image[i:i + 4] != self.patched[i:i + 4]]
        self.assertEqual(diff, [f.WFE_VA - f.VIRT_BASE])
        self.assertEqual(struct.unpack_from("<I", self.patched, diff[0])[0], f.HVC)

    def test_refuses_a_patched_image(self):
        with self.assertRaisesRegex(f.PatchError, "already patched"):
            f.patch_image(self.patched)

    def test_refuses_another_kernel(self):
        image = bytearray(self.image)
        struct.pack_into("<I", image, f.WFE_VA - f.VIRT_BASE + 4, 0xD503_201F)  # nop instead of b .-4
        with self.assertRaisesRegex(f.PatchError, "no wfe loop"):
            f.patch_image(bytes(image))


@unittest.skipUnless(shutil.which("aarch64-linux-gnu-objdump"), "needs aarch64-linux-gnu-objdump")
class Encoding(unittest.TestCase):
    def test_hvc_immediate(self):
        with tempfile.TemporaryDirectory() as td:
            raw = Path(td) / "w.bin"
            raw.write_bytes(struct.pack("<I", f.HVC))
            text = subprocess.run(["aarch64-linux-gnu-objdump", "-D", "-b", "binary", "-m", "aarch64", str(raw)],
                                  check=True, capture_output=True, text=True).stdout
        self.assertIn(f"hvc\t#{f.FATAL_HVC_IMM:#x}", text)


@unittest.skipUnless(SLOW and KC_IMG.is_file() and shutil.which("qemu-system-aarch64"),
                     "set MALUM_SLOW_TESTS=1 (needs QEMU and the M0 inputs)")
class ReportInQemu(unittest.TestCase):
    def test_nested_fault_is_reported(self):
        with tempfile.TemporaryDirectory() as td:
            log = Path(td) / "boot.log"
            subprocess.run([sys.executable, str(REPO_ROOT / "bringup/qemu-gicv3/rk3588_profile_qemu.py"), "--a76",
                            "--ramlog", "--el1-fault-at", hex(COLD_BOOT_C_VA), "--el1-fault-at",
                            hex(SP0_SYNC_VECTOR_VA), "--timeout", "40", "--log", str(log)],
                           capture_output=True, text=True, timeout=300)
            console = log.read_text(errors="replace")
        self.assertIn("[EL2] EL1 FATAL before cpu data, cpu=0x0000000000000004", console, console[-3000:])
        self.assertIn(f"esr_el1=0x0000000002000000 elr_el1={SP0_SYNC_VECTOR_VA:#018x}", console)
        self.assertIn("[EL2]   esr=0x000000005a000000 elr=0xfffffe000a0a2924 x0=0x000000008300ff01", console)
        self.assertIn("[EL2] parking this core", console)


if __name__ == "__main__":
    unittest.main()
