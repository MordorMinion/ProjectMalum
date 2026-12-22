"""AppleARMGICv3: take a CPU's GIC affinity from Aff1, for the RK3588's A76 cores (M5).

Every RK3588 core has MPIDR Aff0 = 0 and its core number in Aff1 (A76s: 0x400..0x700). The kernel finds a
CPU by Aff0 (reset vector) and the stub gives each A76 the virtual MPIDR 0x80000000 | n with n = 4..7, which
is also its device-tree `reg` (phys_id). AppleARMGICv3 instead treats phys_id as the hardware affinity
Aff1:Aff0, in two places (docs/rk3588/cpu-affinity-and-gic.md):

- mapGICMemory matches redistributor frames to CPUs with ml_get_cpu_number(GICR_TYPER[47:32]) and keeps
  the last frame that matches. Patched to call a leaf shim: phys_id = Aff1 when Aff0 is 0, else 0xffff,
  which matches no CPU (the driver logs and skips such frames). On the RK3588 Aff0 is always 0, so the A76
  frames map to CPUs 4..7 and the A55 frames (Aff1 0..3) are skipped. Testing Aff0 makes QEMU behave the
  same: its vCPUs 64..79 all have Aff1 4, and only vCPU 64 (Aff0 0) must match.
- sendIPI builds ICC_SGI1R_EL1 with Aff1 = phys_id[15:8] and target-list bit phys_id[3:0]. Patched to
  Aff1 = phys_id and target list bit 0 (Aff0 = 0).

The kernel's pe_fiq_init (pe_fiq.c, find_gicr_pe_base) wakes the current CPU's redistributor, found by
comparing MPIDR[15:0] with GICR_TYPER[47:32]; in GICv3 mode upstream's EL1 shim supplies the (virtual)
MPIDR. Patched to compare the virtual Aff0 (the core number) in the Aff1 position: `and w0, w8, #0xffff`
becomes `ubfiz w0, w8, #8, #8`. Without it the kernel panics before its first console line on the board
("cannot find GICR base for core 0"); on QEMU it matched vCPU 4's frame instead.

The other affinity user, AppleARMGIC::getSequentialCpuid, looks up ml_get_cpu_number(MPIDR & 0xffff), which
the virtual MPIDR already satisfies. Build-specific (macOS 27.2.1 26B131 vma2): every original is checked
before anything is written. The shim goes in the EL1 shim region, just below gicv3_timer_irq's trampoline;
it clobbers x9, which is dead there (ml_get_cpu_number is called next).
"""
from __future__ import annotations

import struct

from gicv3_timer_irq import SHIM_END_VA, SHIM_IRQ_HOOK_VA, VIRT_BASE, _bl, _branch_target
from gicv3_timer_irq import TRAMP_VA as TIMER_TRAMP_VA

MAP_VA = 0xFFFF_FE00_07FA_FCCC  # mapGICMemory: ubfx x22, x25, #32, #16 (x25 = GICR_TYPER, x22 = phys_id)
MAP_ORIG = 0xD360_BF36
SHIM_VA = TIMER_TRAMP_VA - 0x80

# (VA, original, replacement, what): sendIPI (x8 = phys_id) and pe_fiq_init (w8 = virtual MPIDR).
REWRITES = (
    (0xFFFF_FE00_07FA_FA1C, 0xD348_FD09, 0xAA08_03E9, "sendIPI: lsr x9, x8, #8 -> mov x9, x8 (Aff1 = phys_id)"),
    (0xFFFF_FE00_07FA_FA28, 0x9240_0D0C, 0xD280_000C, "sendIPI: and x12, x8, #0xf -> mov x12, #0 (Aff0 = 0)"),
    (0xFFFF_FE00_0A7F_7B28, 0x1200_3D00, 0x5318_1D00,
     "pe_fiq_init: and w0, w8, #0xffff -> ubfiz w0, w8, #8, #8 (core number as Aff1)"),
)

SHIM = (
    0xD368_BF36,  # ubfx x22, x25, #40, #8      Aff1
    0xF260_1F3F,  # tst  x25, #0xff00000000     Aff0
    0x529F_FFE9,  # mov  w9, #0xffff            no CPU has this phys_id
    0x9A89_02D6,  # csel x22, x22, x9, eq
    0xD65F_03C0,  # ret
)


class PatchError(ValueError):
    pass


def _rd(image: bytes | bytearray, va: int) -> int:
    return struct.unpack_from("<I", image, va - VIRT_BASE)[0]


def patch_image(image: bytes) -> bytes:
    """Return image with the affinity patch; image is the translated vma2 kernel with the EL1 shim."""
    if _rd(image, MAP_VA) != MAP_ORIG:
        raise PatchError(f"unexpected instruction {_rd(image, MAP_VA):#010x} in mapGICMemory at {MAP_VA:#x} "
                         "(not the expected kernel, or already patched)")
    for va, orig, _new, what in REWRITES:
        if _rd(image, va) != orig:
            raise PatchError(f"{what}: found {_rd(image, va):#010x} at {va:#x}")
    shim_tramp = _branch_target(SHIM_IRQ_HOOK_VA, _rd(image, SHIM_IRQ_HOOK_VA))
    if shim_tramp is None or not SHIM_END_VA - 0x8000 <= shim_tramp < SHIM_END_VA:
        raise PatchError("the EL1 shim is not injected (sleh_irq does not branch into its region)")
    if shim_tramp + 32 > SHIM_VA:
        raise PatchError(f"the EL1 shim reaches {shim_tramp + 32:#x}, past the affinity shim at {SHIM_VA:#x}")
    out = bytearray(image)
    struct.pack_into(f"<{len(SHIM)}I", out, SHIM_VA - VIRT_BASE, *SHIM)
    struct.pack_into("<I", out, MAP_VA - VIRT_BASE, _bl(MAP_VA, SHIM_VA))
    for va, _orig, new, _what in REWRITES:
        struct.pack_into("<I", out, va - VIRT_BASE, new)
    return bytes(out)
