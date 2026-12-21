#!/usr/bin/env python3
"""Point the vma2 kernel's serial console at a DesignWare 16550 UART (RK3588 UART2) instead of a PL011.

Supported input: the macOS 27.2.1 (26B131) vma2 kernelcache image laid out from its first segment
(build/work/vma2_arm64_e.img, before or after malum_xlate.py; the patched block has no PAC instructions).
XNU's serial layer calls five PL011 functions through one mapped base (/arm-io/uart0 reg). The RK3588's
UART is a 16550 with 32-bit registers at a 4-byte stride (reg-shift 2):

| Function | PL011 | 16550 after the patch |
| --- | --- | --- |
| receive byte | DR (0x00) & 0xff | RBR (0x00), unchanged |
| receive ready | !FR (0x18) bit 4 RXFE | LSR (0x14) bit 0 DR |
| transmit byte | DR (0x00) = c | THR (0x00), unchanged |
| transmit ready | !FR (0x18) bit 5 TXFF | LSR (0x14) bit 5 THRE |
| init | CR = 0x300, LCR_H = 0x70, CR = 0x301 | no register writes |

Init must not write: offsets 0x2c and 0x30 are the 16550's reserved and shadow-THR registers, so the PL011
writes would send bytes or change nothing useful. The console keeps the line settings the bootloader set
(1,500,000 baud 8N1 on the Orange Pi 5 Plus). Each rewrite keeps the register effects of the original:
w0 holds the 0/1 result, w8 and w9 are scratch as before.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import struct
import sys
import tempfile
from pathlib import Path

IMAGE_VA_BASE = 0xFFFFFE0007004000  # VA of the image's first byte (__TEXT of the kernelcache)
BLOCK_VA = 0xFFFFFE000A7F99D0  # receive byte .. end of init
BLOCK_LEN = 0x78
BLOCK_SHA256 = "3b1c9dae5d9f3ff6b7267528dce1749cd86a13dadfe97cd6aef99f0043639f1f"

# (VA, original instruction, replacement)
REWRITES = (
    (0xFFFFFE000A7F99EC, 0xB9401908, 0xB9401508),  # receive ready: ldr w8, [x8, #24] -> ldr w8, [x8, #20]
    (0xFFFFFE000A7F99F4, 0x0A681120, 0x0A080120),  # bic w0, w9, w8, lsr #4 -> and w0, w9, w8
    (0xFFFFFE000A7F9A14, 0xB9401908, 0xB9401508),  # transmit ready: ldr w8, [x8, #24] -> ldr w8, [x8, #20]
    (0xFFFFFE000A7F9A1C, 0x0A681520, 0x0A481520),  # bic w0, w9, w8, lsr #5 -> and w0, w9, w8, lsr #5
    (0xFFFFFE000A7F9A30, 0xB9003109, 0xD503201F),  # init: str w9, [x8, #48] -> nop
    (0xFFFFFE000A7F9A38, 0xB9002D09, 0xD503201F),  # init: str w9, [x8, #44] -> nop
    (0xFFFFFE000A7F9A40, 0xB9003109, 0xD503201F),  # init: str w9, [x8, #48] -> nop
)


# ---- RAM log ("ring") mode, for boards without a serial console attached ----
# The whole block is rewritten so that transmit also appends each byte to a 1 MiB ring in RAM, which a
# later boot of U-Boot can save after a reset. The five entry points keep their offsets:
#   +0x00 receive byte, +0x14 receive ready, +0x2c transmit byte, +0x3c transmit ready, +0x54 init.
# Transmit writes THR/DR, then branches to the mirror at +0x54, which is also init's entry: init no longer
# programs the UART (as above) and instead appends one byte (its w0) to the ring, harmlessly.
# Mirror: x9 = ring text page (adrp), index u32 at text - 4, byte at text + (index & 0xfffff), the byte's
# cache line cleaned to the point of coherency (dc cvac) so it survives a reset; x9-x11 are scratch.
RING_BYTES = 0x10_0000
UART_BASE_PTR_PAGE = 0xFFFFFE000AC7D000  # page of the mapped UART base pointer (ldr x8, [x8, #2496])
_RING_BLOCKS = {
    # aarch64-linux-gnu-as output; 0x90000008/0x90000009 are adrp x8/x9 placeholders filled by ring_block()
    "16550": (
        0x90000008, 0xF944E108, 0xB9400108, 0x12001D00, 0xD65F03C0,              # rx byte: RBR & 0xff
        0x90000008, 0xF944E108, 0xB9401508, 0x12000100, 0xD65F03C0, 0xD503201F,  # rx ready: LSR & 1
        0x90000008, 0xF944E108, 0xB9000100, 0x14000007,                          # tx byte: THR = w0; b mirror
        0x90000008, 0xF944E108, 0xB9401508, 0x53051500, 0xD65F03C0, 0xD503201F,  # tx ready: LSR >> 5 & 1
        0x90000009, 0xB85FC12A, 0x12004D4A, 0x8B2A412B, 0x39000160,              # mirror: adrp; ldur w10;
        0xD50B7A2B, 0x1100054A, 0xB81FC12A, 0xD65F03C0,                          # and; add; strb; dc cvac;
    ),                                                                           # add; stur; ret
    "pl011": (  # same mirror, PL011 registers as in the original kernel (for QEMU virt)
        0x90000008, 0xF944E108, 0xB9400108, 0x12001D00, 0xD65F03C0,
        0x90000008, 0xF944E108, 0xB9401908, 0x52800029, 0x0A681120, 0xD65F03C0,
        0x90000008, 0xF944E108, 0xB9000100, 0x14000007,
        0x90000008, 0xF944E108, 0xB9401908, 0x52800029, 0x0A681520, 0xD65F03C0,
        0x90000009, 0xB85FC12A, 0x12004D4A, 0x8B2A412B, 0x39000160,
        0xD50B7A2B, 0x1100054A, 0xB81FC12A, 0xD65F03C0,
    ),
}


class PatchError(ValueError):
    pass


def adrp(pc: int, target: int, rd: int) -> int:
    """Encode adrp rd, target (target's 4 KiB page) for an instruction at pc."""
    delta = (target >> 12) - (pc >> 12)
    if not -(1 << 20) <= delta < (1 << 20):
        raise PatchError(f"adrp at {pc:#x} cannot reach {target:#x}")
    imm = delta & 0x1F_FFFF
    return 0x9000_0000 | ((imm & 3) << 29) | ((imm >> 2) << 5) | rd


def ring_block(uart: str, ring_text_va: int) -> bytes:
    """The rewritten console block for ring mode; ring_text_va is the page-aligned kernel VA of the text."""
    if ring_text_va & 0xFFF:
        raise PatchError(f"ring text VA {ring_text_va:#x} is not page aligned")
    words = list(_RING_BLOCKS[uart])
    for i, w in enumerate(words):
        if w in (0x9000_0008, 0x9000_0009):
            target = UART_BASE_PTR_PAGE if w == 0x9000_0008 else ring_text_va
            words[i] = adrp(BLOCK_VA + 4 * i, target, w & 0x1F)
    return struct.pack(f"<{len(words)}I", *words)


def patch_image_ring(image: bytes, ring_text_va: int, uart: str = "16550") -> bytes:
    """Return a copy of image whose console uses uart ("16550" or "pl011") and mirrors output to the ring."""
    off = _block_offset()
    if len(image) < off + BLOCK_LEN:
        raise PatchError(f"image is {len(image):#x} bytes; the console block ends at {off + BLOCK_LEN:#x}")
    if hashlib.sha256(image[off:off + BLOCK_LEN]).hexdigest() != BLOCK_SHA256:
        raise PatchError("console block does not match the unpatched 26B131 vma2 kernel; refusing to patch")
    out = bytearray(image)
    out[off:off + BLOCK_LEN] = ring_block(uart, ring_text_va)
    return bytes(out)


def _block_offset() -> int:
    return BLOCK_VA - IMAGE_VA_BASE


def patch_image(image: bytes) -> bytes:
    """Return a copy of image with the console rewrites applied; PatchError if image is not the supported build."""
    off = _block_offset()
    if len(image) < off + BLOCK_LEN:
        raise PatchError(f"image is {len(image):#x} bytes; the console block ends at {off + BLOCK_LEN:#x}")
    block = image[off:off + BLOCK_LEN]
    if hashlib.sha256(block).hexdigest() != BLOCK_SHA256:
        patched = all(struct.unpack_from("<I", image, va - IMAGE_VA_BASE)[0] == new for va, _, new in REWRITES)
        raise PatchError("console block already patched" if patched else
                         "console block does not match the 26B131 vma2 kernel; refusing to patch")
    out = bytearray(image)
    for va, old, new in REWRITES:
        pos = va - IMAGE_VA_BASE
        if struct.unpack_from("<I", out, pos)[0] != old:  # implied by the hash; kept as the per-site contract
            raise PatchError(f"unexpected instruction at {va:#x}")
        struct.pack_into("<I", out, pos, new)
    return bytes(out)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--in", dest="src", type=Path, default=Path("build/work/vma2_arm64_e.img"))
    ap.add_argument("--out", type=Path, default=Path("build/work/vma2_arm64_e_rk3588.img"))
    args = ap.parse_args(argv)
    if args.src.resolve() == args.out.resolve():
        raise SystemExit("--out must differ from --in; the input is kept unchanged")
    try:
        out = patch_image(args.src.read_bytes())
    except PatchError as e:
        raise SystemExit(f"{args.src}: {e}") from None
    args.out.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=args.out.parent, prefix=args.out.name + ".")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(out)
        os.replace(tmp, args.out)
    except BaseException:
        os.unlink(tmp)
        raise
    print(f"[console-16550] {args.out}: {len(REWRITES)} instructions rewritten, "
          f"sha256 {hashlib.sha256(out).hexdigest()[:16]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
