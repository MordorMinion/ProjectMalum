#!/usr/bin/env python3
"""boards/rk3588-common/gicv3_timer_irq.py: the trampoline's encoding, and (with the M0 kernel) the
checks and the patch on the real image.

With MALUM_SLOW_TESTS=1 and the M0 inputs, also boots the RK3588 profile in QEMU with the monitor core
keeping PPI 27 in Group 1, as on the board (about 2 minutes): the patched kernel must reach the shell."""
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
import gicv3_timer_irq as g  # noqa: E402
import pack_rk3588 as pack  # noqa: E402

KC_IMG = pack.harness.KC_IMG
SLOW = os.environ.get("MALUM_SLOW_TESTS") == "1"


def disassemble(words: list[int], va: int) -> str:
    with tempfile.TemporaryDirectory() as td:
        raw = Path(td) / "t.bin"
        raw.write_bytes(struct.pack(f"<{len(words)}I", *words))
        return subprocess.run(["aarch64-linux-gnu-objdump", "-D", "-b", "binary", "-m", "aarch64",
                               f"--adjust-vma={va:#x}", str(raw)], check=True, capture_output=True,
                              text=True).stdout


class Trampoline(unittest.TestCase):
    @unittest.skipUnless(shutil.which("aarch64-linux-gnu-objdump"), "needs aarch64-linux-gnu-objdump")
    def test_instructions(self):
        text = disassemble(g.trampoline(), g.TRAMP_VA)
        lines = [line.split("\t", 2)[-1].strip() for line in text.splitlines() if "\t" in line]
        self.assertEqual(lines[:9], [
            "cmp\tw0, #0x1b", f"b.ne\t{g.TRAMP_VA + 0x30:#x}  // b.any", "stp\tx29, x30, [sp, #-16]!",
            "mov\tx29, sp", "mrs\tx8, tpidr_el1", "ldr\tx8, [x8, #408]", f"cbz\tx8, {g.TRAMP_VA + 0x24:#x}",
            "mov\tw9, #0xffffffff            \t// #-1", "str\tw9, [x8, #112]"])
        self.assertEqual(lines[9], f"bl\t{g.RTCLOCK_INTR_VA:#x}")
        self.assertEqual(lines[10:], ["ldp\tx29, x30, [sp], #16", "mov\tw0, #0x1b                  \t// #27",
                                      "cmp\tw0, #0x3ff", "ret"])

    def test_fits_in_the_shim_region(self):
        self.assertLessEqual(g.TRAMP_VA + 4 * len(g.trampoline()), g.SHIM_END_VA)


@unittest.skipUnless(KC_IMG.is_file(), f"needs the M0 kernel {KC_IMG}")
class OnTheKernel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.image = KC_IMG.read_bytes()
        cls.patched = g.patch_image(cls.image)

    def test_only_hook_and_trampoline_change(self):
        diff = [i for i in range(0, len(self.image), 4) if self.image[i:i + 4] != self.patched[i:i + 4]]
        hook = g.HOOK_VA - g.VIRT_BASE
        tramp = range(g.TRAMP_VA - g.VIRT_BASE, g.TRAMP_VA - g.VIRT_BASE + 4 * len(g.trampoline()))
        self.assertIn(hook, diff)
        self.assertTrue(all(i == hook or i in tramp for i in diff))
        self.assertEqual(g._branch_target(g.HOOK_VA, g._rd(self.patched, g.HOOK_VA)), g.TRAMP_VA)

    def test_refuses_a_patched_image(self):
        with self.assertRaisesRegex(g.PatchError, "already patched"):
            g.patch_image(self.patched)

    def test_combines_with_the_console_patch(self):
        pack.console_16550.patch_image_ring(self.patched, pack.kernel_va(pack.RAMLOG_TEXT_PA))


@unittest.skipUnless(SLOW and KC_IMG.is_file() and shutil.which("qemu-system-aarch64"),
                     "set MALUM_SLOW_TESTS=1 (needs QEMU and the M0 inputs)")
class SecureGicBoot(unittest.TestCase):
    def test_timer_as_irq_reaches_the_shell(self):
        with tempfile.TemporaryDirectory() as td:
            log = Path(td) / "boot.log"
            run = subprocess.run([sys.executable, str(REPO_ROOT / "bringup/qemu-gicv3/rk3588_profile_qemu.py"),
                                  "--ramlog", "--secure-gic", "--timeout", "400", "--log", str(log)],
                                 capture_output=True, text=True, timeout=600)
        self.assertIn("shell reached", run.stdout, run.stdout[-2000:] + run.stderr[-2000:])
        monitor = (pack.harness.WORK / "rk3588-qemu" / "monitor.bin").read_bytes().split(b"\0", 1)[0].decode()
        running = [line for line in monitor.splitlines() if line.startswith("[MON] gic kernel running")]
        self.assertTrue(running and all("igroupr0=0xffffffff" in line for line in running),
                        "the monitor did not keep PPI 27 in Group 1")


if __name__ == "__main__":
    unittest.main()
