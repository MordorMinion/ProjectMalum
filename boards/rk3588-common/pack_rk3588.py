#!/usr/bin/env python3
"""Pack the Malum boot image for an RK3588 board: one Linux arm64 Image that U-Boot starts with booti.

The image is stage 1 (stage1/, position-independent) followed by its payloads; stage 1 copies each to its
physical address and enters the EL2 stub (malum-xlate/malum_el2.c) at EL2_PA:

    EL2 stub -> EL2_PA, TrustCache -> TC_PA, kernel (console_16550.py applied) -> KC_PA,
    device tree -> DT_PA, boot_args -> BA_PA (rk3588_boot_data.py), ramdisk -> RD_PA (--with-ramdisk)

U-Boot must load the image outside [MALUM_LOW, end of kernel memory); stage 1 checks this at run time.
Inputs are the M0 build outputs (see malum-xlate/README.md, Booting in QEMU). The qemu target swaps the
UART for QEMU virt's PL011 so bringup/qemu-gicv3/rk3588_profile_qemu.py can boot the same packing.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import console_16550  # noqa: E402
import rk3588_boot_data as rk  # noqa: E402  (also puts malum-xlate on sys.path)
import boot_vma2_qemu as harness  # noqa: E402
from malum_pack import BA_PA, DT_PA, EL2_PA, KC_PA, PHYS_BASE, RD_PA, TC_PA  # noqa: E402

STAGE1_DIR = HERE / "stage1"
XLATE_DIR = REPO_ROOT / "malum-xlate"
CFLAGS = [
    "-ffreestanding", "-nostdlib", "-Os", "-std=c11", "-Wall", "-Wextra", "-Werror",
    "-march=armv8.2-a", "-mgeneral-regs-only", "-mstrict-align", "-fno-jump-tables", "-fno-tree-loop-distribute-patterns",
    "-fpie", "-fno-plt", "-fno-stack-protector", "-fno-asynchronous-unwind-tables",
]
PLAN_MAGIC = 0x31534B52
MAX_COPIES = 8
PLAN_HEADER = struct.Struct("<IIQQQQ")
COPY = struct.Struct("<QQQ")
LINE_BYTES = 64
PAYLOAD_ALIGN = 0x1_0000
IMAGE_MAGIC_OFFSET, IMAGE_SIZE_OFFSET = 0x38, 0x10


@dataclass(frozen=True)
class Target:
    name: str
    uart: str  # "16550" or "pl011"
    uart_base: int


RK3588 = Target("rk3588", "16550", rk.UART2[0])
QEMU_VIRT = Target("qemu", "pl011", 0x0900_0000)


@dataclass(frozen=True)
class Payload:
    name: str
    dst_pa: int
    data: bytes


class PackError(ValueError):
    pass


def _run(cmd: list[str]) -> str:
    return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout


def _symbol(elf: Path, name: str) -> int:
    for line in _run(["aarch64-linux-gnu-nm", str(elf)]).splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[2] == name:
            return int(fields[0], 16)
    raise PackError(f"{elf}: symbol {name} not found")


def build_stage1(target: Target, out_dir: Path) -> tuple[bytes, int, int]:
    """Return (binary, file offset of stage1_plan, end of .bss)."""
    elf = out_dir / f"stage1-{target.name}.elf"
    uart = "-DUART_16550" if target.uart == "16550" else "-DUART_PL011"
    _run(["aarch64-linux-gnu-gcc", *CFLAGS, uart, f"-DUART_BASE={target.uart_base:#x}ULL",
          "-static-pie", "-Wl,--no-dynamic-linker", "-Wl,-z,text", "-Wl,--build-id=none", "-Wl,-z,noexecstack",
          "-Wl,--no-warn-rwx-segments", "-Wl,-T," + str(STAGE1_DIR / "stage1.ld"),
          str(STAGE1_DIR / "start.S"), str(STAGE1_DIR / "stage1.c"), "-o", str(elf)])
    if "R_AARCH64" in _run(["aarch64-linux-gnu-readelf", "-rW", str(elf)]):
        raise PackError(f"{elf}: dynamic relocations present; stage 1 would break when booti moves it")
    binary = out_dir / f"stage1-{target.name}.bin"
    _run(["aarch64-linux-gnu-objcopy", "-O", "binary", "--remove-section=.dynamic", "--remove-section=.rela.dyn",
          "--remove-section=.got", "--remove-section=.got.plt", str(elf), str(binary)])
    return binary.read_bytes(), _symbol(elf, "stage1_plan"), _symbol(elf, "__bss_end")


def build_el2_stub(target: Target, out_dir: Path) -> bytes:
    elf, binary = out_dir / f"el2-{target.name}.elf", out_dir / f"el2-{target.name}.bin"
    uart = ["-DMALUM_UART_16550"] if target.uart == "16550" else []
    _run(["aarch64-linux-gnu-gcc", "-ffreestanding", "-nostdlib", "-Os", "-Wall", "-Wextra", "-Werror",
          "-mcpu=cortex-a76", *uart, f"-DMALUM_UART_BASE={target.uart_base:#x}ULL",
          "-Wl,-T," + str(XLATE_DIR / "malum_el2.ld"), str(XLATE_DIR / "malum_el2.S"), str(XLATE_DIR / "malum_el2.c"),
          "-o", str(elf)])
    _run(["aarch64-linux-gnu-objcopy", "-O", "binary", str(elf), str(binary)])
    return binary.read_bytes()


def _align(value: int, alignment: int) -> int:
    return (value + alignment - 1) // alignment * alignment


def pack(stage1: bytes, plan_offset: int, bss_end: int, payloads: list[Payload], entry_pa: int,
         protect: tuple[int, int]) -> bytes:
    """Lay out stage 1 and its payloads and fill in the copy plan; PackError on any layout conflict."""
    if len(payloads) > MAX_COPIES:
        raise PackError(f"{len(payloads)} payloads; stage 1 takes at most {MAX_COPIES}")
    if plan_offset + PLAN_HEADER.size + MAX_COPIES * COPY.size > len(stage1):
        raise PackError("stage1_plan lies outside the stage 1 binary")
    protect_lo, protect_hi = protect
    placed: list[tuple[int, int, str]] = []
    out = bytearray(stage1)
    out.extend(bytes(_align(bss_end, PAYLOAD_ALIGN) - len(out)))
    copies = []
    for p in payloads:
        length = _align(len(p.data), LINE_BYTES)
        dst_end = p.dst_pa + length
        if p.dst_pa % LINE_BYTES or p.dst_pa < protect_lo or dst_end > protect_hi:
            raise PackError(f"{p.name}: {p.dst_pa:#x}..{dst_end:#x} not line-aligned inside "
                            f"{protect_lo:#x}..{protect_hi:#x}")
        for lo, hi, other in placed:
            if p.dst_pa < hi and lo < dst_end:
                raise PackError(f"{p.name} ({p.dst_pa:#x}..{dst_end:#x}) overlaps {other} ({lo:#x}..{hi:#x})")
        placed.append((p.dst_pa, dst_end, p.name))
        copies.append((len(out), p.dst_pa, length))
        out.extend(p.data)
        out.extend(bytes(length - len(p.data)))
    if not protect_lo <= entry_pa < protect_hi:
        raise PackError(f"entry {entry_pa:#x} outside the protected region")
    PLAN_HEADER.pack_into(out, plan_offset, PLAN_MAGIC, len(copies), len(out), protect_lo, protect_hi, entry_pa)
    for i, copy in enumerate(copies):
        COPY.pack_into(out, plan_offset + PLAN_HEADER.size + i * COPY.size, *copy)
    struct.pack_into("<Q", out, IMAGE_SIZE_OFFSET, len(out))
    if struct.unpack_from("<I", out, IMAGE_MAGIC_OFFSET)[0] != 0x644D5241:
        raise PackError("stage 1 lacks the Image header magic")
    return bytes(out)


def standard_payloads(el2_stub: bytes, tc_blob: bytes, kernel: bytes, dt_blob: bytes, boot_args: bytes,
                      ramdisk: bytes | None) -> list[Payload]:
    payloads = [Payload("EL2 stub", EL2_PA, el2_stub), Payload("TrustCache", TC_PA, tc_blob),
                Payload("kernel", KC_PA, kernel), Payload("device tree", DT_PA, dt_blob),
                Payload("boot_args", BA_PA, boot_args)]
    if ramdisk is not None:
        payloads.append(Payload("ramdisk", RD_PA, ramdisk))
    return payloads


def protected_region(mem_size: int) -> tuple[int, int]:
    return rk.MALUM_LOW, PHYS_BASE + mem_size


def write_atomically(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=path.parent, prefix=path.name + ".")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        os.chmod(tmp, 0o644)
        os.replace(tmp, path)
    except BaseException:
        os.unlink(tmp)
        raise


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path, default=Path("build/rk3588/malum-rk3588.img"))
    ap.add_argument("--with-ramdisk", action="store_true", help=f"include {harness.RD_IMG} (M4)")
    ap.add_argument("--mem-size", type=lambda s: int(s, 0), default=rk.MEM_SIZE)
    ap.add_argument("--reserved", type=rk.parse_region, action="append", default=[],
                    help="firmware region BASE:SIZE from the M1 report; repeatable")
    ap.add_argument("--extra-args", default="", help="extra XNU boot-args")
    args = ap.parse_args(argv)

    inputs = [rk.DT_IN, harness.KC_IMG, harness.RD_TC] + ([harness.RD_IMG] if args.with_ramdisk else [])
    for path in inputs:
        if not path.is_file():
            raise SystemExit(f"missing input {path}: see malum-xlate/README.md, Booting in QEMU")
    work = args.out.parent / "work"
    work.mkdir(parents=True, exist_ok=True)
    ramdisk = harness.RD_IMG.read_bytes() if args.with_ramdisk else None
    rd_len = len(ramdisk) if ramdisk is not None else 0
    try:
        rk.check_layout(args.mem_size, rd_len, args.reserved)
        tc_blob = harness.build_trustcache()
        kernel = console_16550.patch_image(harness.KC_IMG.read_bytes())
        dt_blob = rk.build_device_tree(rk.DT_IN.read_bytes(), rk.ORANGEPI_5_PLUS, args.mem_size, len(tc_blob), rd_len)
        boot_args = rk.build_boot_args(len(dt_blob), args.mem_size, rd_len, args.extra_args)
        stage1, plan_offset, bss_end = build_stage1(RK3588, work)
        payloads = standard_payloads(build_el2_stub(RK3588, work), tc_blob, kernel, dt_blob, boot_args, ramdisk)
        image = pack(stage1, plan_offset, bss_end, payloads, EL2_PA, protected_region(args.mem_size))
    except (rk.LayoutError, console_16550.PatchError, PackError) as e:
        raise SystemExit(f"pack_rk3588: {e}") from None
    write_atomically(args.out, image)
    lo, hi = protected_region(args.mem_size)
    print(f"[pack-rk3588] {args.out}: {len(image) / 2**20:.1f} MiB, sha256 {hashlib.sha256(image).hexdigest()}\n"
          f"[pack-rk3588] load it below {lo:#x} or at/after {hi:#x}, then: booti <addr> - ${{fdtcontroladdr}}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
