"""Report a fatal EL1 exception taken before the kernel has per-CPU data (bring-up diagnostic).

An exception taken at EL1 on SP_EL1 goes to XNU's fleh_synchronous_sp1. When TPIDR_EL1 (or the thread's
cpu data) is still zero it cannot panic: it branches to a `wfe; b` loop, and the CPU stops silently with
ESR_EL1, ELR_EL1 and FAR_EL1 still describing the fault (seen on the Orange Pi 5 Plus with the kernel on the
A76, before the first console line). The patch replaces that `wfe` with `hvc #FATAL_HVC_IMM`; the stub built
with MALUM_EL1_FATAL_HVC_IMM prints the EL1 fault registers and the trap history, then parks the core. The
loop is reached only from that path (checked against every branch in the 26B131 image).
"""
from __future__ import annotations

import struct

from gicv3_timer_irq import VIRT_BASE

WFE_VA = 0xFFFF_FE00_09EC_E754  # fleh_synchronous_sp1 without cpu data: wfe; b .-4
WFE = 0xD503_205F
FATAL_HVC_IMM = 0x4D46
HVC = 0xD400_0002 | FATAL_HVC_IMM << 5


class PatchError(ValueError):
    pass


def patch_image(image: bytes) -> bytes:
    off = WFE_VA - VIRT_BASE
    found = struct.unpack_from("<I", image, off)[0]
    if found != WFE:
        state = "already patched" if found == HVC else "not the expected kernel"
        raise PatchError(f"found {found:#010x} at {WFE_VA:#x}, expected wfe ({state})")
    if struct.unpack_from("<I", image, off + 4)[0] != 0x17FF_FFFF:  # b .-4
        raise PatchError(f"no wfe loop at {WFE_VA:#x}")
    out = bytearray(image)
    struct.pack_into("<I", out, off, HVC)
    return bytes(out)
