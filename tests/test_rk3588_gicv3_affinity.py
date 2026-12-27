#!/usr/bin/env python3
"""boards/rk3588-common/gicv3_affinity.py: the shim's encoding and the patch on the real image (with the M0
kernel), and the A76 targets of pack_rk3588.

With MALUM_SLOW_TESTS=1 and the M0 inputs, also boots QEMU with the kernel on the A76 MPIDRs (vCPUs 64, 80,
96, 112) and the timer as an IRQ, as on the board (about 2 minutes): all four CPUs must enter the kernel and
the shell must be reached."""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "boards" / "rk3588-common"))
sys.path.insert(0, str(REPO_ROOT / "tests"))
import gicv3_affinity as g  # noqa: E402
import gicv3_timer_irq  # noqa: E402
import pack_rk3588 as pack  # noqa: E402
from test_rk3588_gicv3_timer_irq import disassemble  # noqa: E402

KC_IMG = pack.harness.KC_IMG
SLOW = os.environ.get("MALUM_SLOW_TESTS") == "1"
HAVE_OBJDUMP = shutil.which("aarch64-linux-gnu-objdump") is not None


def instructions(words, va: int) -> list[str]:
    return [line.split("\t", 2)[-1].strip() for line in disassemble(list(words), va).splitlines() if "\t" in line]


class Shim(unittest.TestCase):
    @unittest.skipUnless(HAVE_OBJDUMP, "needs aarch64-linux-gnu-objdump")
    def test_instructions(self):
        self.assertEqual(instructions(g.SHIM, g.SHIM_VA), [
            "ubfx\tx22, x25, #40, #8", "tst\tx25, #0xff00000000", "mov\tw9, #0xffff                \t// #65535",
            "csel\tx22, x22, x9, eq\t// eq = none", "ret"])

    @unittest.skipUnless(HAVE_OBJDUMP, "needs aarch64-linux-gnu-objdump")
    def test_rewrites(self):
        self.assertEqual([instructions([orig, new], va) for va, orig, new, _ in g.REWRITES],
                         [["lsr\tx9, x8, #8", "mov\tx9, x8"], ["and\tx12, x8, #0xf", "mov\tx12, #0x0                   \t// #0"],
                          ["and\tw0, w8, #0xffff", "ubfiz\tw0, w8, #8, #8"]])

    def test_below_the_timer_trampoline(self):
        self.assertLessEqual(g.SHIM_VA + 4 * len(g.SHIM), gicv3_timer_irq.TRAMP_VA)
        self.assertGreaterEqual(g.SHIM_VA, gicv3_timer_irq.SHIM_END_VA - 0x8000)


@unittest.skipUnless(KC_IMG.is_file(), f"needs the M0 kernel {KC_IMG}")
class OnTheKernel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.image = gicv3_timer_irq.patch_image(KC_IMG.read_bytes())
        cls.patched = g.patch_image(cls.image)

    def test_only_the_three_sites_and_the_shim_change(self):
        diff = {i for i in range(0, len(self.image), 4) if self.image[i:i + 4] != self.patched[i:i + 4]}
        shim = set(range(g.SHIM_VA - g.VIRT_BASE, g.SHIM_VA - g.VIRT_BASE + 4 * len(g.SHIM), 4))
        sites = {g.MAP_VA - g.VIRT_BASE} | {va - g.VIRT_BASE for va, *_ in g.REWRITES}
        self.assertEqual(diff, shim | sites)
        self.assertEqual(g._branch_target(g.MAP_VA, g._rd(self.patched, g.MAP_VA)), g.SHIM_VA)

    def test_refuses_a_patched_image(self):
        with self.assertRaisesRegex(g.PatchError, "already patched"):
            g.patch_image(self.patched)

    def test_refuses_another_rewrite_site(self):
        image = bytearray(self.image)
        va = g.REWRITES[1][0]
        image[va - g.VIRT_BASE:va - g.VIRT_BASE + 4] = b"\x1f\x20\x03\xd5"  # nop
        with self.assertRaisesRegex(g.PatchError, "sendIPI: and"):
            g.patch_image(bytes(image))

    def test_refuses_a_kernel_without_the_shim(self):
        image = bytearray(self.image)
        off = gicv3_timer_irq.SHIM_IRQ_HOOK_VA - g.VIRT_BASE
        image[off:off + 4] = b"\x1f\x20\x03\xd5"
        with self.assertRaisesRegex(g.PatchError, "not injected"):
            g.patch_image(bytes(image))

    def test_leaves_the_timer_trampoline_intact(self):
        start = gicv3_timer_irq.TRAMP_VA - g.VIRT_BASE
        size = 4 * len(gicv3_timer_irq.trampoline())
        self.assertEqual(self.patched[start:start + size], self.image[start:start + size])


class A76Targets(unittest.TestCase):
    CPU_OFF = r"movk\t[xw]0, #0x8400, lsl #16"  # the upper half of PSCI's number for it, 0x84000002

    def test_rk3588(self):
        t = pack.a76(pack.RK3588)
        self.assertEqual((t.boot_cpu, t.gicr_base), (4, 0xFE70_0000))
        self.assertEqual((t.debug_pa, t.cspmu_pa), (0xFD12_4000, 0xFD12_C000))

    def test_qemu(self):
        t = pack.a76(pack.QEMU_VIRT)
        self.assertEqual((t.boot_cpu, t.gicr_base), (4, 0x080A_0000 + 64 * 0x2_0000))  # vCPU 64's frame

    @unittest.skipUnless(shutil.which("aarch64-linux-gnu-gcc") and HAVE_OBJDUMP, "needs the aarch64 toolchain")
    def test_stub_hands_off_to_mpidr_0x400(self):
        with tempfile.TemporaryDirectory() as td:
            pack.build_el2_stub(pack.a76(pack.RK3588), Path(td), ramlog=True, wdt_deadline_s=240, monitor=True)
            text = subprocess.run(["aarch64-linux-gnu-objdump", "-d", str(Path(td) / "el2-rk3588.elf")],
                                  check=True, capture_output=True, text=True).stdout
            strings = (Path(td) / "el2-rk3588.bin").read_bytes()
        self.assertIn("mov\tx1, #0x400", text)
        self.assertIn(b"[EL2] kernel boot CPU ", strings)
        self.assertNotIn(b"[EL2] monitor core mpidr=", strings)  # the bootloader's core is the monitor
        self.assertNotRegex(text, self.CPU_OFF)  # and stays on

    @unittest.skipUnless(shutil.which("aarch64-linux-gnu-gcc") and HAVE_OBJDUMP, "needs the aarch64 toolchain")
    def test_core_that_hands_off_goes_off_without_a_monitor(self):
        with tempfile.TemporaryDirectory() as td:
            pack.build_el2_stub(pack.a76(pack.RK3588), Path(td), ramlog=True, wdt_deadline_s=240, monitor=False)
            text = subprocess.run(["aarch64-linux-gnu-objdump", "-d", str(Path(td) / "el2-rk3588.elf")],
                                  check=True, capture_output=True, text=True).stdout
        self.assertRegex(text, self.CPU_OFF)  # so that the kernel can start it


@unittest.skipUnless(SLOW and KC_IMG.is_file() and shutil.which("qemu-system-aarch64"),
                     "set MALUM_SLOW_TESTS=1 (needs QEMU and the M0 inputs)")
class A76Boot(unittest.TestCase):
    def test_four_cpus_reach_the_shell(self):
        with tempfile.TemporaryDirectory() as td:
            log = Path(td) / "boot.log"
            run = subprocess.run([sys.executable, str(REPO_ROOT / "bringup/qemu-gicv3/rk3588_profile_qemu.py"),
                                  "--a76", "--ramlog", "--secure-gic", "--timeout", "400", "--log", str(log)],
                                 capture_output=True, text=True, timeout=600)
            console = log.read_bytes()
        self.assertIn("kernel CPUs entered: 4 of 4", run.stdout, run.stdout[-2000:] + run.stderr[-2000:])
        self.assertIn("shell reached", run.stdout, run.stdout[-2000:])
        self.assertIn(b"[EL2] kernel boot CPU 0x0000000000000004", console)


if __name__ == "__main__":
    unittest.main()
