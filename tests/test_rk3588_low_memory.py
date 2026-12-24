#!/usr/bin/env python3
"""boards/rk3588-common/low_memory.py: which addresses the new check makes write-combined, by running its instructions, and
the patch on a made-up image and (with the M0 kernel) on the real one."""
from __future__ import annotations

import struct
import sys
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "boards" / "rk3588-common"))
import low_memory as low  # noqa: E402
import pack_rk3588 as pack  # noqa: E402
import rk3588_boot_data as rk  # noqa: E402

KC_IMG = pack.harness.KC_IMG
DEVICE = 0x60_0000_0000_001C


def run(address: int) -> int:
    """x0 after the new instructions, with a device page in x0 and the address in x1"""
    x, equal = [0] * 31, False
    x[0], x[1] = DEVICE, address
    for word in low.NEW:
        d, n, m = word & 31, word >> 5 & 31, word >> 16 & 31
        if word == 0xD65F_03C0:
            return x[0]
        if word >> 22 == 0xD100_0000 >> 22:  # sub, immediate
            x[d] = x[n] - (word >> 10 & 0xFFF)
        elif word >> 22 == 0xF100_0000 >> 22 and d == 31:  # cmp, immediate
            equal = x[n] == word >> 10 & 0xFFF
        elif word >> 22 == 0xD340_0000 >> 22 and word >> 10 & 63 == 63:  # lsr
            x[d] = x[n] >> (word >> 16 & 63)
        elif word >> 21 == 0x9A80_0000 >> 21 and word >> 10 & 63 == 0:  # csel, eq
            x[d] = x[n] if equal else x[m]
        else:
            raise AssertionError(f"unknown instruction {word:#x}")
    raise AssertionError("no return")


class LowMemory(unittest.TestCase):
    def test_addresses(self) -> None:
        combined = (0, 0x6000_0000, 0xEFFF_FFFF, 0x1_0000_0000, rk.PHYS_BASE + rk.HIGH_SHIFT, rk.HIGH_END - 1)
        device = (0xF000_0000, 0xFDD9_0000, 0xFFFF_FFFF, 0x4_0000_0000, 0x9_0000_0000, 0xA_4000_0000)
        for address in combined:
            self.assertEqual(run(address), DEVICE - 0x18, hex(address))
        for address in device:
            self.assertEqual(run(address), DEVICE, hex(address))

    def test_patch(self) -> None:
        at = low.VA - low.VIRT_BASE
        images = [bytes(at) + struct.pack("<9I", *low.OLD) + bytes(64)]
        if KC_IMG.is_file():
            images.append(KC_IMG.read_bytes())
        for before in images:
            after = low.patch_image(before)
            self.assertEqual(struct.unpack_from("<9I", after, at), low.NEW)
            self.assertEqual((before[:at], before[at + 36:]), (after[:at], after[at + 36:]))
            for other in (after, bytes(at + 100), b""):
                with self.assertRaises(low.PatchError):
                    low.patch_image(other)


if __name__ == "__main__":
    unittest.main()
