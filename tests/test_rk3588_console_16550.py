#!/usr/bin/env python3
"""boards/rk3588-common/console_16550.py: input checks, the exact rewrite set, and the behaviour of the
patched console functions, emulated against modelled PL011 and 16550 registers. Tests that need the
26B131 kernel image (build/work/vma2_arm64_e.img, never in the repository) skip without it."""
from __future__ import annotations

import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "boards" / "rk3588-common"))
import console_16550 as con  # noqa: E402

KERNEL_IMG = Path(os.environ.get("MALUM_WORK_DIR", REPO_ROOT / "build" / "work")) / "vma2_arm64_e.img"
HAVE_KERNEL = KERNEL_IMG.is_file()
try:
    import unicorn
    import unicorn.arm64_const as a64
except ImportError:
    unicorn = None

RECEIVE_BYTE, RECEIVE_READY = 0xFFFFFE000A7F99D0, 0xFFFFFE000A7F99E4
TRANSMIT_BYTE, TRANSMIT_READY, INIT = 0xFFFFFE000A7F99FC, 0xFFFFFE000A7F9A0C, 0xFFFFFE000A7F9A24
UART_BASE_PTR = 0xFFFFFE000AC7D9C0  # global the five functions load the mapped base from
UART_VA = 0x10000000
RETURN_VA = 0x20000000


class InputChecks(unittest.TestCase):
    def test_short_image_is_rejected(self):
        with self.assertRaisesRegex(con.PatchError, "block ends"):
            con.patch_image(bytes(0x1000))

    def test_other_build_is_rejected(self):
        with self.assertRaisesRegex(con.PatchError, "does not match"):
            con.patch_image(bytes(con._block_offset() + con.BLOCK_LEN))

    def test_rewrites_lie_inside_the_hashed_block(self):
        for va, old, new in con.REWRITES:
            self.assertTrue(con.BLOCK_VA <= va < con.BLOCK_VA + con.BLOCK_LEN and va % 4 == 0, hex(va))
            self.assertNotEqual(old, new)


@unittest.skipUnless(HAVE_KERNEL, f"{KERNEL_IMG} not built")
class RealImage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.original = KERNEL_IMG.read_bytes()
        cls.patched = con.patch_image(cls.original)

    def test_only_the_seven_words_change(self):
        self.assertEqual(len(self.patched), len(self.original))
        changed = [i for i in range(0, len(self.original), 4)
                   if self.original[i:i + 4] != self.patched[i:i + 4]]
        self.assertEqual(changed, [va - con.IMAGE_VA_BASE for va, _, _ in con.REWRITES])

    def test_patching_twice_is_refused(self):
        with self.assertRaisesRegex(con.PatchError, "already patched"):
            con.patch_image(self.patched)

    def test_cli_writes_output_and_keeps_input(self):
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "k.img"
            subprocess.run([sys.executable, str(REPO_ROOT / "boards/rk3588-common/console_16550.py"),
                            "--in", str(KERNEL_IMG), "--out", str(out)], check=True, capture_output=True)
            self.assertEqual(out.read_bytes(), self.patched)
            self.assertEqual(sorted(p.name for p in Path(td).iterdir()), ["k.img"])
            same = subprocess.run([sys.executable, str(REPO_ROOT / "boards/rk3588-common/console_16550.py"),
                                   "--in", str(KERNEL_IMG), "--out", str(KERNEL_IMG)], capture_output=True)
            self.assertNotEqual(same.returncode, 0)


@unittest.skipUnless(HAVE_KERNEL and unicorn, "needs the kernel image and python3-unicorn")
class EmulatedConsole(unittest.TestCase):
    """Runs the console functions on unicorn. The UART page is plain memory: each call sets the status
    register first and records every write to the page."""

    @classmethod
    def setUpClass(cls):
        original = KERNEL_IMG.read_bytes()
        cls.images = {"pl011": original, "16550": con.patch_image(original)}

    def call(self, flavour: str, func: int, regs: dict[int, int], x0: int = 0):
        image = self.images[flavour]
        emu = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
        page = func & ~0xFFF
        emu.mem_map(page, 0x1000)
        emu.mem_write(page, image[page - con.IMAGE_VA_BASE:page - con.IMAGE_VA_BASE + 0x1000])
        emu.mem_map(UART_BASE_PTR & ~0xFFF, 0x1000)
        emu.mem_write(UART_BASE_PTR, struct.pack("<Q", UART_VA))
        emu.mem_map(UART_VA, 0x1000)
        for off, value in regs.items():
            emu.mem_write(UART_VA + off, struct.pack("<I", value))
        emu.mem_map(RETURN_VA, 0x1000)
        writes = []
        emu.hook_add(unicorn.UC_HOOK_MEM_WRITE, lambda _u, _a, addr, size, value, _d:
                     writes.append((addr - UART_VA, size, value)), begin=UART_VA, end=UART_VA + 0xFFF)
        emu.reg_write(a64.UC_ARM64_REG_X0, x0)
        emu.reg_write(a64.UC_ARM64_REG_LR, RETURN_VA)
        emu.emu_start(func, RETURN_VA, count=64)
        self.assertEqual(emu.reg_read(a64.UC_ARM64_REG_PC), RETURN_VA, "function did not return")
        return emu.reg_read(a64.UC_ARM64_REG_X0) & 0xFFFFFFFF, writes

    def test_reference_pl011_behaviour(self):
        self.assertEqual(self.call("pl011", TRANSMIT_READY, {0x18: 0x00})[0], 1)
        self.assertEqual(self.call("pl011", TRANSMIT_READY, {0x18: 0x20})[0], 0)  # TXFF
        self.assertEqual(self.call("pl011", RECEIVE_READY, {0x18: 0x10})[0], 0)  # RXFE
        self.assertEqual(self.call("pl011", RECEIVE_READY, {0x18: 0x00})[0], 1)
        self.assertEqual(self.call("pl011", INIT, {})[1], [(0x30, 4, 0x300), (0x2C, 4, 0x70), (0x30, 4, 0x301)])

    def test_transmit_ready_follows_lsr_thre(self):
        for lsr, ready in ((0x00, 0), (0x20, 1), (0x60, 1), (0x1F, 0), (0xFFFFFFDF, 0)):
            with self.subTest(lsr=hex(lsr)):
                self.assertEqual(self.call("16550", TRANSMIT_READY, {0x14: lsr, 0x18: 0x20})[0], ready)

    def test_receive_ready_follows_lsr_dr(self):
        for lsr, ready in ((0x00, 0), (0x01, 1), (0x61, 1), (0x60, 0), (0xFFFFFFFE, 0)):
            with self.subTest(lsr=hex(lsr)):
                self.assertEqual(self.call("16550", RECEIVE_READY, {0x14: lsr, 0x18: 0x10})[0], ready)

    def test_data_paths_use_offset_zero(self):
        self.assertEqual(self.call("16550", TRANSMIT_BYTE, {}, x0=0x41)[1], [(0x00, 4, 0x41)])
        self.assertEqual(self.call("16550", RECEIVE_BYTE, {0x00: 0x1C3})[0], 0xC3)

    def test_init_writes_no_register(self):
        self.assertEqual(self.call("16550", INIT, {})[1], [])

    def test_status_functions_write_nothing(self):
        for func in (TRANSMIT_READY, RECEIVE_READY, RECEIVE_BYTE):
            self.assertEqual(self.call("16550", func, {0x14: 0x21})[1], [])


RING_VA = 0xFFFFFE000C300000  # kernel VA of pack_rk3588.RAMLOG_TEXT_PA


class RingBlock(unittest.TestCase):
    """Ring mode needs no kernel image: the whole block is generated. Checks its encodings and, on
    unicorn, that transmit writes the UART and appends to the ring, which wraps at RING_BYTES."""

    def test_entry_points_and_encodings(self):
        for uart in ("16550", "pl011"):
            block = con.ring_block(uart, RING_VA)
            self.assertEqual(len(block), con.BLOCK_LEN)
            words = struct.unpack("<30I", block)
            self.assertEqual(words[0], 0x90002428)  # adrp x8 of the original block, re-encoded
            self.assertEqual(words[14], 0x14000007)  # transmit: b +0x54
            self.assertEqual(words[21], con.adrp(INIT, RING_VA, 9))
            self.assertEqual(words[29], 0xD65F03C0)
        with self.assertRaisesRegex(con.PatchError, "page aligned"):
            con.ring_block("16550", RING_VA + 8)
        with self.assertRaisesRegex(con.PatchError, "cannot reach"):
            con.adrp(INIT, INIT + (1 << 33), 9)

    def test_patch_image_ring_checks_the_block(self):
        fake = bytearray(con._block_offset() + con.BLOCK_LEN)
        with self.assertRaisesRegex(con.PatchError, "does not match"):
            con.patch_image_ring(bytes(fake), RING_VA)
        with self.assertRaisesRegex(con.PatchError, "ends at"):
            con.patch_image_ring(b"", RING_VA)

    @unittest.skipUnless(unicorn, "needs python3-unicorn")
    def test_transmit_mirrors_into_the_ring(self):
        emu = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
        page = con.BLOCK_VA & ~0xFFF
        emu.mem_map(page, 0x1000)
        emu.mem_write(con.BLOCK_VA, con.ring_block("16550", RING_VA))
        emu.mem_map(UART_BASE_PTR & ~0xFFF, 0x1000)
        emu.mem_write(UART_BASE_PTR, struct.pack("<Q", UART_VA))
        emu.mem_map(UART_VA, 0x1000)
        emu.mem_map(RING_VA - 0x1000, 0x1000 + con.RING_BYTES)
        emu.mem_map(RETURN_VA, 0x1000)
        uart_writes = []
        emu.hook_add(unicorn.UC_HOOK_MEM_WRITE, lambda _u, _a, addr, size, value, _d:
                     uart_writes.append((addr - UART_VA, value)), begin=UART_VA, end=UART_VA + 0xFFF)

        def call(func, x0=0):
            emu.reg_write(a64.UC_ARM64_REG_X0, x0)
            emu.reg_write(a64.UC_ARM64_REG_LR, RETURN_VA)
            emu.emu_start(func, RETURN_VA, count=64)
            return emu.reg_read(a64.UC_ARM64_REG_X0) & 0xFFFFFFFF

        def index():
            return struct.unpack("<I", emu.mem_read(RING_VA - 4, 4))[0]

        for ch in b"M3\n":
            call(TRANSMIT_BYTE, ch)
        self.assertEqual(uart_writes, [(0, ord("M")), (0, ord("3")), (0, ord("\n"))])
        self.assertEqual(bytes(emu.mem_read(RING_VA, 3)), b"M3\n")
        self.assertEqual(index(), 3)
        call(INIT, 0x41)  # init appends its w0 and writes no register
        self.assertEqual((bytes(emu.mem_read(RING_VA + 3, 1)), index(), len(uart_writes)), (b"A", 4, 3))
        emu.mem_write(UART_VA + 0x14, struct.pack("<I", 0x21))  # LSR: THRE | DR
        self.assertEqual((call(TRANSMIT_READY), call(RECEIVE_READY)), (1, 1))
        emu.mem_write(RING_VA - 4, struct.pack("<I", con.RING_BYTES - 1))
        call(TRANSMIT_BYTE, ord("x"))
        call(TRANSMIT_BYTE, ord("y"))
        self.assertEqual(bytes(emu.mem_read(RING_VA + con.RING_BYTES - 1, 1)), b"x")
        self.assertEqual((bytes(emu.mem_read(RING_VA, 1)), index()), (b"y", 1))  # wrapped to the start


if __name__ == "__main__":
    unittest.main()
