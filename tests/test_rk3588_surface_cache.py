#!/usr/bin/env python3
"""boards/rk3588-common/surface_cache.py: the checks and the patch, on a made-up image and (with the M0 kernel) on the real
one."""
from __future__ import annotations

import struct
import sys
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "boards" / "rk3588-common"))
import pack_rk3588 as pack  # noqa: E402
import surface_cache as s  # noqa: E402

KC_IMG = pack.harness.KC_IMG


def image(key: bytes = s.KEY, store: int = s.STORE) -> bytes:
    """The property's name on the page after the code, and the instructions around the store."""
    base = s.STORE_VA - s.VIRT_BASE
    out = bytearray(base + 0x3000)
    page = 1  # adrp x1, <next page>
    struct.pack_into("<2I", out, s.KEY_VA - s.VIRT_BASE, 0x9000_0001 | (page & 3) << 29, 0x9100_0021 | 0x45 << 10)
    struct.pack_into("<4I", out, base - 12, *s.CONTEXT, store)
    at = ((s.KEY_VA & ~0xFFF) + 0x1045) - s.VIRT_BASE
    out[at : at + len(key)] = key
    return bytes(out)


class Patch(unittest.TestCase):
    def check(self, before: bytes) -> None:
        after = s.patch_image(before)
        at = s.STORE_VA - s.VIRT_BASE
        self.assertEqual(struct.unpack_from("<I", after, at)[0], 0xB900_9E7F)  # str wzr, [x19, #0x9c]
        self.assertEqual(before[:at], after[:at])
        self.assertEqual(before[at + 4 :], after[at + 4 :])
        with self.assertRaises(s.PatchError):
            s.patch_image(after)

    def test_made_up_image(self) -> None:
        self.check(image())

    def test_refuses_another_kernel(self) -> None:
        for other in (image(key=b"IOSurfaceSomething\0"), image(store=0xB900_9E68), bytes(len(image()))):
            with self.subTest(), self.assertRaises(s.PatchError):
                s.patch_image(other)

    @unittest.skipUnless(KC_IMG.is_file(), f"needs the M0 kernel {KC_IMG}")
    def test_real_kernel(self) -> None:
        self.check(KC_IMG.read_bytes())


if __name__ == "__main__":
    unittest.main()
