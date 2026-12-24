"""Give IOSurfaces normal cached memory, whatever cache mode their maker asks for.

macOS makes the backing of some windows (Terminal's, for example) and of the display write-combined. The kernel clears such
pages through its own cached mapping first. On Apple's processors the two views of memory agree, and the kernel is built
for that: it cleans nothing. On the Cortex-A76 the zeros stay in the caches and are written back later, on top of what the
application has drawn meanwhile: of a Terminal window three quarters of the 64-byte lines were zero.

IOSurface::parse_properties stores the mode that the property "IOSurfaceCacheMode" gives. The patch makes it store 0, which
means that the memory's own mode is used, and that is cached. The GPU does not see the caches in either case: who shares a
surface with it cleans them (malum-kext/mali_surface.cpp, iomfb_rk3588.cpp).

Since December 2026 malum-xlate/a76_cache.S cleans such pages before they are mapped write-combined, which cures the zeros
too. This patch stays because the display driver and WindowServer read surfaces with the CPU, and reads of write-combined
memory are slow. The desktop has not been measured without it.
"""
from __future__ import annotations

import struct

VIRT_BASE = 0xFFFF_FE00_0700_4000  # kernel VA of image offset 0 (malum_pack.KC_PA)
KEY_VA = 0xFFFF_FE00_0964_15AC  # IOSurface::parse_properties: adrp and add for the property's name
STORE_VA = 0xFFFF_FE00_0964_15D4
KEY = b"IOSurfaceCacheMode\0"
CONTEXT = (0x1218_0D08, 0x7128_011F, 0x1A9F_3109)  # and w8, w8, #0xf00; cmp w8, #0xa00; csel w9, w8, wzr, lo
STORE = 0xB900_9E69  # str w9, [x19, #0x9c]
STORE_ZERO = STORE | 31  # str wzr, [x19, #0x9c]


class PatchError(ValueError):
    pass


def _words(image: bytes | bytearray, va: int, count: int) -> tuple[int, ...]:
    return struct.unpack_from(f"<{count}I", image, va - VIRT_BASE)


def _address(pc: int, adrp: int, add: int) -> int | None:
    """What `adrp xN, ...; add xM, xN, #...` at pc computes, or None if it is something else."""
    if adrp & 0x9F00_0000 != 0x9000_0000 or add & 0xFFC0_0000 != 0x9100_0000 or adrp & 31 != add >> 5 & 31:
        return None
    pages = (adrp >> 5 & 0x7_FFFF) << 2 | adrp >> 29 & 3
    pages -= (pages & 0x10_0000) << 1
    return (pc & ~0xFFF) + (pages << 12) + (add >> 10 & 0xFFF)


def patch_image(image: bytes) -> bytes:
    """Return the image with the changed store; image is the translated vma2 kernel."""
    key = _address(KEY_VA, *_words(image, KEY_VA, 2))
    if key is None or image[key - VIRT_BASE : key - VIRT_BASE + len(KEY)] != KEY:
        raise PatchError(f"no reference to {KEY[:-1].decode()} at {KEY_VA:#x} (not the expected kernel)")
    found = _words(image, STORE_VA - 4 * len(CONTEXT), len(CONTEXT) + 1)
    if found != (*CONTEXT, STORE):
        raise PatchError(f"unexpected instructions before {STORE_VA:#x}: {' '.join(f'{w:08x}' for w in found)}")
    out = bytearray(image)
    struct.pack_into("<I", out, STORE_VA - VIRT_BASE, STORE_ZERO)
    return bytes(out)
