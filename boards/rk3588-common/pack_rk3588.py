#!/usr/bin/env python3
"""Pack the Malum boot image for an RK3588 board: one Linux arm64 Image that U-Boot starts with booti.

The image is stage 1 (stage1/, position-independent) followed by its payloads; stage 1 copies each to its
physical address and enters the EL2 stub (malum-xlate/malum_el2.c) at EL2_PA:

    EL2 stub -> EL2_PA, TrustCache -> TC_PA, kernel (console_16550.py applied) -> KC_PA,
    device tree -> DT_PA, boot_args -> BA_PA (rk3588_boot_data.py), ramdisk -> RD_PA (--with-ramdisk)

With --ramlog (boards without a serial console attached) the kernel console and the stub also write
everything to a 1 MiB ring in RAM (RAMLOG_TEXT_PA, inside the kernel's loaded region), and on the board
the stub keeps the RK3588 watchdog fed until --wdt-deadline, so the board resets and U-Boot can save the
ring (bringup/m3-card). The ring payload is zeroed by stage 1 at every boot.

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
import uuid
from dataclasses import dataclass, replace
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import console_16550  # noqa: E402
import el1_fatal_report  # noqa: E402
import gicv3_affinity  # noqa: E402
import gicv3_timer_irq  # noqa: E402
import apple_usb  # noqa: E402
import apple_usb_dt  # noqa: E402
import low_memory  # noqa: E402
import surface_cache  # noqa: E402
import system_root  # noqa: E402
import rk3588_boot_data as rk  # noqa: E402  (also puts malum-xlate on sys.path)
import boot_vma2_qemu as harness  # noqa: E402
from malum_pack import BA_PA, DT_PA, EL2_PA, KC_PA, PHYS_BASE, RD_PA, TC_PA, VIRT_BASE  # noqa: E402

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

# RAM log: a 4 KiB header page (magic, layout text, u32 write index in its last word) followed by the ring.
RAMLOG_TEXT_PA = 0x4830_0000
RAMLOG_HEADER_PA = RAMLOG_TEXT_PA - 0x1000
RAMLOG_MAGIC = b"MALUM RAMLOG v1\n"
WDT_NS_BASE = 0xFEAF_0000  # RK3588 WDT_NS (DesignWare); TF-A routes its timeout to a global reset
DEFAULT_WDT_DEADLINE_S = 150
DEFAULT_HEARTBEAT_S = 10
MONITOR_PA = 0x482E_0000  # monitor core's text log: after m3_card's canary, before the RAM log header
MONITOR_BYTES = 0x1_F000
MONITOR_MAGIC = b"MALUM MONITOR v1\n"
MONITOR_PERIOD_S = 2
IMAGE_MAGIC_OFFSET, IMAGE_SIZE_OFFSET = 0x38, 0x10


@dataclass(frozen=True)
class Target:
    name: str
    uart: str  # "16550" or "pl011"
    uart_base: int
    gicd_base: int
    gicr_base: int  # redistributor frame of the boot core
    monitor_mpidr: int  # spare core for the EL2 monitor (PSCI CPU_ON target)
    debug_pa: int | None = None  # boot core's CoreSight debug block (EDPRSR)
    cspmu_pa: int | None = None  # boot core's CoreSight PMU block (PMPCSR)
    aff1_stride: int = rk.GICR_FRAME_BYTES  # bytes between the redistributor frames of MPIDR Aff1 n and n + 1
    boot_cpu: int | None = None  # kernel boot core (Aff1) when it is not the bootloader's core (A76 mode)


# CPU0 debug and CS-PMU blocks: Rockchip BSP rk3588-linux.dtsi, nodes "rockchip,debug" and "rockchip,cspmu".
RK3588 = Target("rk3588", "16550", rk.UART2[0], rk.GICD[0], rk.GICR[0], 0x100, 0xFD10_4000, 0xFD10_C000)
RK3588_A76_DEBUG_PA, RK3588_A76_CSPMU_PA = 0xFD12_4000, 0xFD12_C000  # CPU4's blocks, same source
# QEMU virt gives vCPU n Aff1 = n // 16, Aff0 = n % 16: vCPUs 64, 80, 96, 112 have the A76 MPIDRs.
QEMU_VIRT = Target("qemu", "pl011", 0x0900_0000, 0x0800_0000, 0x080A_0000, 0x1,
                   aff1_stride=16 * rk.GICR_FRAME_BYTES)


def a76(target: Target) -> Target:
    """target with the kernel on the A76 cores (M5): the stub hands off to the first, and the bootloader's
    A55 runs the monitor, which watches that core's redistributor and CoreSight blocks."""
    core = rk.A76_CORES[0]
    debug_pa, cspmu_pa = ((RK3588_A76_DEBUG_PA, RK3588_A76_CSPMU_PA) if target.name == RK3588.name
                          else (target.debug_pa, target.cspmu_pa))
    return replace(target, gicr_base=target.gicr_base + core * target.aff1_stride, debug_pa=debug_pa,
                   cspmu_pa=cspmu_pa, boot_cpu=core)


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


def build_el2_stub(target: Target, out_dir: Path, ramlog: bool = False, wdt_deadline_s: int | None = None,
                   heartbeat_s: int | None = None, monitor: bool = False, force_group1: bool = False,
                   pa_shift: int = 0, dram_end: int = rk.HIGH_END) -> bytes:
    """The EL2 stub for target; ramlog adds the RAM log, wdt_deadline_s the watchdog keep-alive (board only),
    heartbeat_s a periodic dump of timer and GIC state (traps WFI), monitor the monitor core (log at MONITOR_PA);
    force_group1 (QEMU test aid, needs monitor) makes the monitor keep the boot core's PPIs in Group 1;
    pa_shift moves the kernel's physical layout up (shift_payloads)."""
    elf, binary = out_dir / f"el2-{target.name}.elf", out_dir / f"el2-{target.name}.bin"
    defines = ["-DMALUM_UART_16550"] if target.uart == "16550" else []
    if ramlog:
        # With the RAM log the kernel is patched with el1_fatal_report (main).
        defines += [f"-DMALUM_RAMLOG_PA={RAMLOG_TEXT_PA + pa_shift:#x}ULL",
                    f"-DMALUM_EL1_FATAL_HVC_IMM={el1_fatal_report.FATAL_HVC_IMM:#x}u"]
    if target.name == RK3588.name:
        defines.append("-DMALUM_RK806=1")  # both boards have this power chip, on the same pins
    if wdt_deadline_s:
        if target.name != RK3588.name:
            raise PackError("the watchdog keep-alive is for the RK3588 board only")
        defines += [f"-DMALUM_WDT_BASE={WDT_NS_BASE:#x}ULL", f"-DMALUM_WDT_DEADLINE_S={wdt_deadline_s}ULL"]
    if heartbeat_s:
        defines.append(f"-DMALUM_EL2_HEARTBEAT_S={heartbeat_s}ULL")
    if monitor:
        defines += [f"-DMALUM_EL2_MONITOR_PA={MONITOR_PA + pa_shift:#x}ULL", f"-DMALUM_MON_LOG_BYTES={MONITOR_BYTES:#x}u",
                    f"-DMALUM_MON_MPIDR={target.monitor_mpidr:#x}ULL", f"-DMALUM_MON_PERIOD_S={MONITOR_PERIOD_S}u",
                    f"-DMALUM_MON_FAST_S={wdt_deadline_s or DEFAULT_WDT_DEADLINE_S}u"]
        if force_group1:
            if target.name == RK3588.name:
                raise PackError("force_group1 is a QEMU test aid: the RK3588 GIC already ignores the kernel's Group 0")
            defines.append("-DMALUM_MON_FORCE_GROUP1=1")
            if target.boot_cpu is not None:
                defines += [f"-DMALUM_MON_FORCE_FRAMES={len(rk.A76_CORES)}u",
                            f"-DMALUM_MON_FORCE_STRIDE={target.aff1_stride:#x}u"]
        if target.debug_pa is not None and target.cspmu_pa is not None:
            defines += [f"-DMALUM_MON_DEBUG_PA={target.debug_pa:#x}ULL",
                        f"-DMALUM_MON_CSPMU_PA={target.cspmu_pa:#x}ULL"]
    if target.boot_cpu is not None:
        # Kernel CPUs are numbered by core (virtual MPIDR Aff0 = 4..7); PSCI targets carry it in Aff1.
        defines += ["-DMALUM_MAX_CPUS=8", "-DMALUM_PSCI_AFF1=1", "-DMALUM_SMP_FLUSH=1",
                    f"-DMALUM_BOOT_CPU={target.boot_cpu}ULL"]
    if heartbeat_s or monitor:
        defines += [f"-DMALUM_GICR_BASE={target.gicr_base:#x}ULL", f"-DMALUM_GICD_BASE={target.gicd_base:#x}ULL"]
    link = []
    if pa_shift:
        defines += [f"-DMALUM_PA_SHIFT={pa_shift:#x}", f"-DMALUM_DRAM_END={dram_end:#x}ULL"]
        link = [f"-Wl,--defsym=malum_pa_shift={pa_shift:#x}"]
    # The stub runs with the MMU off (Device memory): no unaligned accesses, no FP/SIMD.
    _run(["aarch64-linux-gnu-gcc", "-ffreestanding", "-nostdlib", "-Os", "-Wall", "-Wextra", "-Werror",
          "-mcpu=cortex-a76", "-mstrict-align", "-mgeneral-regs-only", *defines, f"-DMALUM_UART_BASE={target.uart_base:#x}ULL",
          *link, "-Wl,-T," + str(XLATE_DIR / "malum_el2.ld"), str(XLATE_DIR / "malum_el2.S"), str(XLATE_DIR / "malum_el2.c"),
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


def kernel_va(pa: int) -> int:
    """VA of pa in the kernel's static mapping of its loaded region (boot_args virtBase/physBase)."""
    return pa - PHYS_BASE + VIRT_BASE


def ramlog_payload() -> Payload:
    """Header page plus zeroed ring; must end at or below RD_PA, inside top_kd (rk3588_boot_data)."""
    ring = console_16550.RING_BYTES
    if RAMLOG_TEXT_PA + ring > RD_PA or RAMLOG_HEADER_PA < BA_PA + 0x1000:
        raise PackError("the RAM log does not fit between boot_args and the ramdisk")
    text = (f"ring text at {RAMLOG_TEXT_PA:#x}, {ring:#x} bytes; u32 write index at {RAMLOG_TEXT_PA - 4:#x}\n"
            "written by the patched kernel console and the EL2 stub (boards/rk3588-common/pack_rk3588.py)\n")
    header = bytearray(0x1000)
    header[:len(RAMLOG_MAGIC)] = RAMLOG_MAGIC
    header[len(RAMLOG_MAGIC):len(RAMLOG_MAGIC) + len(text)] = text.encode()
    return Payload("RAM log", RAMLOG_HEADER_PA, bytes(header) + bytes(ring))


def monitor_payload() -> Payload:
    """Zeroed log for the monitor core; it writes MONITOR_MAGIC first. Inside top_kd, below the RAM log."""
    if MONITOR_PA < BA_PA + 0x1000 or MONITOR_PA + MONITOR_BYTES > RAMLOG_HEADER_PA:
        raise PackError("the monitor log does not fit between boot_args and the RAM log")
    return Payload("monitor log", MONITOR_PA, bytes(MONITOR_BYTES))


def shift_payloads(payloads: list[Payload], pa_shift: int) -> list[Payload]:
    """The same payloads pa_shift higher: only the EL2 stub, the device tree and boot_args hold physical
    addresses, and they are built for the shift; the kernel is position-independent in physical memory."""
    return [replace(p, dst_pa=p.dst_pa + pa_shift) for p in payloads]


def protected_region(mem_size: int, pa_shift: int = 0) -> tuple[int, int]:
    return rk.MALUM_LOW + pa_shift, PHYS_BASE + pa_shift + mem_size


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
    ap.add_argument("--system-root", type=Path, metavar="DIR",
                    help="boot full macOS from the disk's System volume instead of a ramdisk; DIR holds the "
                         "*.trustcache files of the installed system")
    ap.add_argument("--trust-tool", type=Path, action="append", default=[],
                    help="with --system-root: also trust this ad hoc signed program (apfs_grow); repeatable")
    ap.add_argument("--kernel", type=Path, default=harness.KC_IMG,
                    help=f"translated kernel, e.g. with build_malum_kext.py --nvme-only (default {harness.KC_IMG})")
    ap.add_argument("--board", choices=sorted(rk.BOARDS), default="orangepi-5-plus")
    ap.add_argument("--ram-gb", type=int, choices=sorted(rk.HIGH_ENDS), default=16, help="how much the board has (default 16)")
    ap.add_argument("--mem-size", type=lambda s: int(s, 0))
    ap.add_argument("--high-memory", action="store_true",
                    help="run the kernel from the DRAM above 4 GiB, with "
                         + " or ".join(f"{rk.high_mem_size(gb) / 2**30:.1f} GiB of memory on a board with {gb}" for gb in sorted(rk.HIGH_ENDS))
                         + f", instead of {rk.MEM_SIZE / 2**30:.1f}")
    ap.add_argument("--gpu-memory", type=lambda s: int(s, 0), default=0, metavar="BYTES",
                    help=f"with --high-memory: this much of the DRAM below 4 GiB for the Mali's buffers, at most {rk.GPU_MEMORY:#x}")
    ap.add_argument("--gpu-borrow", type=lambda s: int(s, 0), default=0, metavar="BYTES",
                    help="with --gpu-memory: when that is used up, the Mali's buffers can take this much of macOS's memory")
    ap.add_argument("--apple-usb", type=Path, metavar="FILE",
                    help="apple_usb.json of build_malum_kext.py --apple-usb: the USB 3 controllers of malum_xhci_bar and "
                         "malum_xhci_bar2 go to Apple's USB stack (sets malum_usb=apple; needs malum_usb_dma)")
    ap.add_argument("--reserved", type=rk.parse_region, action="append", default=[],
                    help="firmware region BASE:SIZE from the M1 report; repeatable")
    ap.add_argument("--boot-uuid", type=uuid.UUID, help="with --system-root: UUID of the APFS volume group to start "
                    "(diskutil info /), which the login window needs")
    ap.add_argument("--dram-vendor", help="maker of the memory, for System Information. The first lines on the serial console "
                    "have its number: 0x1 Samsung, 0x6 SK hynix, 0xff Micron")
    ap.add_argument("--extra-args", default="", help="extra XNU boot-args")
    ap.add_argument("--ramlog", action="store_true",
                    help="mirror the console to the RAM log and keep the watchdog fed (no serial console)")
    ap.add_argument("--wdt-deadline", type=int, default=DEFAULT_WDT_DEADLINE_S,
                    help=f"with --ramlog: seconds the stub feeds the watchdog (default {DEFAULT_WDT_DEADLINE_S}; "
                         "0 = do not touch it)")
    ap.add_argument("--heartbeat", type=int, default=DEFAULT_HEARTBEAT_S,
                    help=f"with --ramlog: seconds between the stub's timer/GIC state dumps (default "
                         f"{DEFAULT_HEARTBEAT_S}; 0 = none)")
    ap.add_argument("--no-monitor", action="store_true",
                    help="with --ramlog: do not start the monitor core (PC samples of the boot core)")
    ap.add_argument("--a76", action="store_true",
                    help="M5: run the kernel on the four A76 cores (the A55 hands off and runs the monitor)")
    ap.add_argument("--a55", type=int, choices=range(5), default=0, metavar="N",
                    help="with --a76: give the kernel N of the A55 cores as well (0 to 4; the fourth is the one that hands off and "
                         "would run the monitor)")
    args = ap.parse_args(argv)
    if args.system_root and args.with_ramdisk:
        ap.error("--system-root and --with-ramdisk exclude each other")
    if args.a55 and not args.a76:
        ap.error("--a55 needs --a76")
    if args.a55 == 4 and args.ramlog and not args.no_monitor:
        ap.error("--a55 4 needs --no-monitor: both want the core that hands off")
    shift = rk.HIGH_SHIFT if args.high_memory else 0
    if args.mem_size is None:
        args.mem_size = rk.high_mem_size(args.ram_gb) if args.high_memory else rk.MEM_SIZE
    if args.trust_tool and not args.system_root:
        ap.error("--trust-tool needs --system-root")

    inputs = [rk.DT_IN, args.kernel, *args.trust_tool] + ([] if args.system_root else [harness.RD_TC]) + ([harness.RD_IMG] if args.with_ramdisk else [])
    for path in inputs:
        if not path.is_file():
            raise SystemExit(f"missing input {path}: see malum-xlate/README.md, Booting in QEMU")
    work = args.out.parent / "work"
    work.mkdir(parents=True, exist_ok=True)
    ramdisk = harness.RD_IMG.read_bytes() if args.with_ramdisk else None
    rd_len = len(ramdisk) if ramdisk is not None else 0
    try:
        high_end = rk.HIGH_ENDS[args.ram_gb]
        rk.check_layout(args.mem_size, rd_len, args.reserved, shift, high_end)
        if args.gpu_memory:
            if not args.high_memory:
                raise rk.LayoutError("--gpu-memory needs --high-memory")
            args.extra_args += " " + rk.gpu_pool_args(args.gpu_memory, args.gpu_borrow, args.mem_size)
        if args.apple_usb:
            args.extra_args += " malum_usb=apple"
        tc_blob = (system_root.build_trustcache(args.system_root, args.trust_tool) if args.system_root
                   else harness.build_trustcache())
        kernel = surface_cache.patch_image(gicv3_timer_irq.patch_image(args.kernel.read_bytes()))
        if args.high_memory:
            kernel = low_memory.patch_image(kernel)
        if args.a76:
            kernel = gicv3_affinity.patch_image(kernel)
        kernel = (console_16550.patch_image_ring(el1_fatal_report.patch_image(kernel), kernel_va(RAMLOG_TEXT_PA))
                  if args.ramlog else console_16550.patch_image(kernel))
        dt_blob = rk.build_device_tree(rk.DT_IN.read_bytes(), rk.BOARDS[args.board], args.mem_size, len(tc_blob), rd_len,
                                       cpus=rk.A76_CORES + (1, 2, 3, 0)[:args.a55] if args.a76 else rk.A55_CORES,
                                       root_matching=system_root.ROOT_MATCH_SYSTEM if args.system_root else None,
                                       pa_shift=shift, boot_uuid=args.boot_uuid, dram_vendor=args.dram_vendor,
                                       display=any(a.startswith("malum_vop=") for a in args.extra_args.split()))
        if args.apple_usb:
            frame_pa = apple_usb_dt.frame_phys(apple_usb_dt.layout_frame_va(args.apple_usb), rk.VIRT_BASE,
                                               rk.PHYS_BASE + shift)
            dt_blob = apple_usb.add_nodes(dt_blob, frame_pa, apple_usb.controllers(args.extra_args))
        boot_args = rk.build_boot_args(len(dt_blob), args.mem_size, rd_len, args.extra_args, shift)
        target = a76(RK3588) if args.a76 else RK3588
        stage1, plan_offset, bss_end = build_stage1(target, work)
        stub = build_el2_stub(target, work, ramlog=args.ramlog,
                              wdt_deadline_s=args.wdt_deadline if args.ramlog else None,
                              heartbeat_s=args.heartbeat if args.ramlog else None,
                              monitor=args.ramlog and not args.no_monitor, pa_shift=shift, dram_end=high_end)
        payloads = standard_payloads(stub, tc_blob, kernel, dt_blob, boot_args, ramdisk)
        if args.ramlog:
            payloads.append(ramlog_payload())
            if not args.no_monitor:
                payloads.append(monitor_payload())
        image = pack(stage1, plan_offset, bss_end, shift_payloads(payloads, shift), EL2_PA + shift,
                     protected_region(args.mem_size, shift))
    except (rk.LayoutError, apple_usb.LayoutError, console_16550.PatchError, gicv3_timer_irq.PatchError, gicv3_affinity.PatchError,
            surface_cache.PatchError, el1_fatal_report.PatchError, PackError) as e:
        raise SystemExit(f"pack_rk3588: {e}") from None
    write_atomically(args.out, image)
    lo, hi = protected_region(args.mem_size, shift)
    print(f"[pack-rk3588] {args.out}: {len(image) / 2**20:.1f} MiB, sha256 {hashlib.sha256(image).hexdigest()}\n"
          f"[pack-rk3588] load it below {lo:#x} or at/after {hi:#x}, then: booti <addr> - ${{fdtcontroladdr}}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
