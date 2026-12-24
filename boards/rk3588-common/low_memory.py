"""Let macOS use memory outside its own area as write-combined.

With --high-memory the kernel's area is the DRAM above 4 GiB. The DRAM below holds what drivers share with devices: the
screen, the USB and sound buffers, the GPU's memory. XNU's wimg_to_pte maps an address outside its area as device memory
even when write-combining is asked for. Programs cannot copy to device memory with unaligned or cache-line instructions, and
writes to it are slow. The patch replaces that check, for write-combining only, by the RK3588's address map: below 16 GiB
everything is DRAM but the devices at 0xf0000000 to 0xffffffff.
"""
from __future__ import annotations

import struct

from surface_cache import VIRT_BASE, PatchError

VA = 0xFFFF_FE00_0A08_252C  # wimg_to_pte + 0xa4: VM_WIMG_WCOMB and VM_WIMG_RT
OLD = (
    0xF0FE_C108,  # adrp x8, gDramBase
    0xF940_6108,  # ldr x8, [x8, #0xc0]
    0xF0FE_C109,  # adrp x9, gDramSize
    0xF940_6529,  # ldr x9, [x9, #0xc8]
    0xD100_600A,  # sub x10, x0, #0x18: x0 is a device page, x10 a write-combined one
    0xCB08_0028,  # sub x8, x1, x8
    0xEB09_011F,  # cmp x8, x9
    0x9A80_3140,  # csel x0, x10, x0, lo
    0xD65F_03C0,  # ret
)
NEW = (
    0xD100_600A,  # sub x10, x0, #0x18
    0xD35C_FC29,  # lsr x9, x1, #28
    0xF100_3D3F,  # cmp x9, #15
    0x9A8A_000A,  # csel x10, x0, x10, eq
    0xD362_FC29,  # lsr x9, x1, #34
    0xF100_013F,  # cmp x9, #0
    0x9A80_0140,  # csel x0, x10, x0, eq
    0xD65F_03C0,  # ret
    0xD65F_03C0,
)


def patch_image(image: bytes) -> bytes:
    """Return the image with the changed check; image is the translated vma2 kernel."""
    at = VA - VIRT_BASE
    if len(image) < at + 4 * len(OLD) or struct.unpack_from(f"<{len(OLD)}I", image, at) != OLD:
        raise PatchError(f"no wimg_to_pte at {VA:#x} (not the expected kernel)")
    return image[:at] + struct.pack(f"<{len(NEW)}I", *NEW) + image[at + 4 * len(NEW):]
