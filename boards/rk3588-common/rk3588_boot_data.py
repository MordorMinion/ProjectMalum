#!/usr/bin/env python3
"""Build the Apple device tree and boot_args the vma2 kernel receives on an RK3588 board.

M2 to M4 profile (docs/rk3588/cpu-affinity-and-gic.md): one CPU, the boot Cortex-A55 (MPIDR 0x000), console
on UART2 (DW 16550, see console_16550.py), GIC-600, 24 MHz generic timer. Input is the stock
DeviceTree.vma2macosap.bin of macOS 27.2.1 (26B131). The physical layout is Malum's (malum_pack.py), because
the EL2 stub hard-codes it; only the memory size differs: on the RK3588 the DRAM below 4 GiB ends at
0xf0000000, where the peripheral window starts, so Malum's default size would run into MMIO.

Addresses are from Linux' rk3588-base.dtsi (GPL-2.0+ or MIT), as summarised in
docs/rk3588/M-1-unixnu-evaluation.md. The firmware's reserved memory (bringup/hello-el2 prints it) is passed
with --reserved and must not overlap what Malum loads or the kernel manages.
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
import uuid
from dataclasses import dataclass
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "malum-xlate"))
from appledt import DeviceTree, Property  # noqa: E402
from malum_pack import (BA_PA, DT_IN, DT_PA, EL2_PA, PANIC_SIZE, PHYS_BASE, RD_PA, TC_PA, VIRT_BASE,  # noqa: E402
                        drop_product_util, set_debug_ack_timeout, set_panic_region)
from nvram import NVRAMBootSpec, empty_bank  # noqa: E402

TIMER_HZ = 24_000_000
A55_NOMINAL_HZ = 1_800_000_000  # reported clock only; the core runs at the bootloader's setting
A76_NOMINAL_HZ = 2_400_000_000
A55_CORES = (0,)  # M2..M4: the boot A55 alone (MPIDR 0x000)
A76_CORES = (4, 5, 6, 7)  # M5: the four A76s (MPIDR 0x400..0x700); the stub hands off to the first
ARM_IO_BASE, ARM_IO_SIZE = 0xF000_0000, 0x1000_0000
GICD = (0xFE60_0000, 0x1_0000)
GICR_FRAME_BYTES = 0x2_0000
GICR = (0xFE68_0000, 8 * GICR_FRAME_BYTES)  # 4 x A55 + 4 x A76; AppleARMGICv3 needs a multiple of 128 KiB
GITS = (0xFE64_0000, 0x2_0000)  # ITS0; the third gic range, not mapped by AppleARMGICv3::mapGICMemory
UART2 = (0xFEB5_0000, 0x1000)
DRAM_LOW_END = 0xF000_0000
MALUM_LOW = EL2_PA - 0x10_0000  # EL2 stub stacks sit just below EL2_PA; keep the 1 MiB below it clear
MEM_SIZE = 0xAC00_0000  # PHYS_BASE .. 0xEEF04000
# --high-memory: the whole layout moved up by HIGH_SHIFT, into the DRAM above 4 GiB. That is one piece up to HIGH_ENDS[GiB of
# the board]. 16: measured (docs/rk3588/evidence/m1-2026-12-20-orangepi5plus.log); the chip has a hole there. 8: by the same map, in
# which the last 256 MiB always lie 3.75 GiB higher, where the devices are not in the way. Not seen on a board yet.
HIGH_SHIFT = 0xC000_0000
HIGH_ENDS = {8: 0x2_0000_0000, 16: 0x3_FC00_0000}
HIGH_END = HIGH_ENDS[16]
HIGH_SPARE = 0x10F_C000  # left free below the end
HIGH_MEM_SIZE = HIGH_END - HIGH_SPARE - PHYS_BASE - HIGH_SHIFT  # to 0x3faf04000
PAGE_BYTES = 0x4000
GPU_BLOCK = 0x20_0000
# What is left for the GPU's buffers of the DRAM below 4 GiB: from after the memory that Rockchip's firmware may have closed
# (its OP-TEE lies at 0x08400000 to 0x09400000) to what the bootloader keeps at the end of bank 0, but for the gap where other
# drivers have theirs (malum_audio_dma to the end of malum_vop_fb, orangepi_5_plus.sh).
GPU_POOL, GPU_POOL_END = 0x0A00_0000, 0xE800_0000
GPU_GAP, GPU_GAP_END = 0x5000_0000, 0x6800_0000
GPU_MEMORY = GPU_POOL_END - GPU_POOL - (GPU_GAP_END - GPU_GAP)
DROP_ARM_IO = ("pcie", "aes", "avp-ctrr", "avp-rtc", "avp-sealed-registers", "gfx", "pl061-buttons", "pvpanic",
               "iosurface-mapper", "pl031-rtc")  # malum_pack.py's list
# The RK3588 has no PL031. Without an RTC the kernel boots, but waits about 60 s for one and starts its
# clock at 1970-01-01 (measured in QEMU with rk3588_profile_qemu.py).
# debug: malum_pack.py's 0x14e without 0x4 (DB_NMI). With that bit the kernel waits for a debugger after a panic, and the board stands still
# until somebody switches it off; without it the board restarts (XNU, osfmk/kern/debug.c: panicDebugging).
BASE_BOOT_ARGS = "debug=0x14a serial=3 -v -noprogressonce keepsyms=1 -vm_compressor_wk_sw"
RD_PREBOOT_UUID = b"D10C5F4D-49C2-499F-96A2-16C7463AC473\x00"  # as malum_pack.py


@dataclass(frozen=True)
class Board:
    product_name: str
    dram_type: str


ORANGEPI_5_PLUS = Board(product_name="Orange Pi 5 Plus", dram_type="LPDDR4X")
ROCK_5B_PLUS = Board(product_name="Radxa ROCK 5B+", dram_type="LPDDR5")
BOARDS = {"orangepi-5-plus": ORANGEPI_5_PLUS, "rock-5b-plus": ROCK_5B_PLUS}


class LayoutError(ValueError):
    pass


def high_mem_size(ram_gb: int) -> int:
    """Bytes for the kernel with --high-memory on a board with this much RAM."""
    return HIGH_ENDS[ram_gb] - HIGH_SPARE - PHYS_BASE - HIGH_SHIFT


def check_layout(mem_size: int, rd_len: int, reserved: list[tuple[int, int]], pa_shift: int = 0,
                 high_end: int = HIGH_END) -> None:
    """Reject a memory size or ramdisk that leaves the low DRAM bank, or a firmware region Malum would overwrite."""
    if mem_size <= 0 or mem_size % PAGE_BYTES:
        raise LayoutError(f"memory size {mem_size:#x} is not a positive multiple of 16 KiB")
    if pa_shift not in (0, HIGH_SHIFT):
        raise LayoutError(f"physical shift {pa_shift:#x} is neither 0 nor {HIGH_SHIFT:#x}")
    mem_end, bank_end = PHYS_BASE + pa_shift + mem_size, high_end if pa_shift else DRAM_LOW_END
    # The report of a kernel panic lies behind the kernel's memory: RAM that the kernel does not manage (malum_pack.panic_region_layout()
    # says why). Without it the panic itself faults, over and over, and the board neither reports nor restarts.
    if mem_end + PANIC_SIZE > bank_end:
        raise LayoutError(f"kernel memory and the panic log end at {mem_end + PANIC_SIZE:#x}, past the DRAM bank end {bank_end:#x}")
    if rd_len and RD_PA + pa_shift + rd_len > mem_end:
        raise LayoutError(f"ramdisk ends at {RD_PA + pa_shift + rd_len:#x}, past kernel memory end {mem_end:#x}")
    for base, size in reserved:
        if size <= 0 or base < 0:
            raise LayoutError(f"invalid reserved region {base:#x}+{size:#x}")
        if base < mem_end + PANIC_SIZE and base + size > MALUM_LOW + pa_shift:
            raise LayoutError(f"firmware region {base:#x}..{base + size:#x} overlaps Malum's "
                              f"{MALUM_LOW + pa_shift:#x}..{mem_end + PANIC_SIZE:#x}")


def gpu_pool_args(gpu_size: int, borrow: int = 0, mem_size: int = HIGH_MEM_SIZE) -> str:
    """Boot-args for the memory of the GPU's buffers (mali_rk3588.cpp), with --high-memory: DRAM below 4 GiB, which macOS does
    not have, and as much as `borrow` bytes of macOS's when that is used up. low_memory.py lets macOS map the former
    write-combined."""
    size = gpu_size // GPU_BLOCK * GPU_BLOCK
    if not 0 < size <= GPU_MEMORY:
        raise LayoutError(f"{gpu_size:#x} bytes for the GPU do not fit in {GPU_POOL:#x}..{GPU_POOL_END:#x}")
    if not 0 <= borrow <= mem_size * 3 // 4:
        raise LayoutError(f"the GPU cannot borrow {borrow:#x} bytes of {mem_size:#x}")
    above = min(size, GPU_POOL_END - GPU_GAP_END)
    base = GPU_GAP_END if above == size else GPU_GAP - (size - above)
    args = f"malum_mali_pool={base:#x} malum_mali_pool_size={GPU_GAP_END + above - base:#x} malum_mali_borrow={borrow:#x}"
    if base < GPU_GAP:
        args += f" malum_mali_gap={GPU_GAP:#x} malum_mali_gap_size={GPU_GAP_END - GPU_GAP:#x}"
    return args


def _drop(dt: DeviceTree, path: str) -> None:
    parent = path.rsplit("/", 1)[0]
    if path in dt.children.get(parent, []):
        dt.children[parent].remove(path)
        dt.nodes.pop(path, None)
        dt.children.pop(path, None)


# Interrupts (INTIDs, level-high) that the kext takes by the name of a node: lines of the PCIe controllers at 0xfe190000
# and 0xfe180000 (INTx), EHCI and OHCI of each USB 2 port, the video decoder's first core, the
# first RGA3 core and the AV1 decoder. From Linux's rk3588-base.dtsi, the last two from Rockchip's manual.
INTERRUPTS = {"malum-eth0": (282,), "malum-eth1": (277,), "malum-usb2": (247, 248, 250, 251),
              "malum-vdec": (127,), "malum-rga": (146,), "malum-av1": (140,)}


def add_interrupts(dt: DeviceTree) -> None:
    gic = dt.get("/device-tree/arm-io/gic", "AAPL,phandle")
    for name, lines in INTERRUPTS.items():
        path = f"/device-tree/arm-io/{name}"
        dt.nodes[path] = {"name": Property("name", name.encode() + b"\x00"),
                          "compatible": Property("compatible", b"malum,interrupts\x00"),
                          "interrupt-parent": Property("interrupt-parent", gic),
                          "interrupts": Property("interrupts", b"".join(struct.pack("<II", n, 1) for n in lines))}
        dt.children["/device-tree/arm-io"].append(path)
        dt.children[path] = []


def build_device_tree(stock: bytes, board: Board, mem_size: int, tc_len: int, rd_len: int = 0,
                      random_seed: bytes | None = None, cpus: tuple[int, ...] = A55_CORES,
                      root_matching: bytes | None = None, pa_shift: int = 0, display: bool = False,
                      boot_uuid: uuid.UUID | None = None, dram_vendor: str | None = None) -> bytes:
    """boot_uuid: APFS volume group that macOS starts from, for kern.bootuuid.
    dram_vendor: the memory's maker, for System Information; boards of one kind differ in it.
    display: announce one display (for display_rk3588.cpp).
    cpus: hardware core numbers (MPIDR Aff1) the kernel runs on, boot CPU first. Each becomes cpuN with
    cpu-id N and reg = its core number, which the stub also puts in the virtual MPIDR's Aff0."""
    dt = DeviceTree(stock)
    dt.resolve_placeholders()
    dt.set_u32("/device-tree", "clock-frequency", TIMER_HZ)
    dt.set("/device-tree", "platform-name", b"vma2macos\x00")
    chosen = "/device-tree/chosen"
    dt.put_u64(chosen, "dram-base", PHYS_BASE + pa_shift)
    dt.put_u64(chosen, "dram-size", mem_size + PANIC_SIZE)
    dt.put(chosen, "dram-type", board.dram_type.encode() + b"\x00")
    if dram_vendor:
        dt.put(chosen, "dram-vendor", dram_vendor.encode() + b"\x00")
    dt.put(chosen, "random-seed", os.urandom(256) if random_seed is None else random_seed)
    dt.put(chosen, "protected-data-access", bytes(4))
    dt.put(chosen, "sepfw-load-at-boot", bytes(4))
    set_debug_ack_timeout(dt)
    # No SEP or iBoot System Container: has-xart must be absent, not zero (see malum_pack.py).
    for node, prop in (("defaults", "has-xart"), ("defaults", "force-sep-nonce"), ("filesystems-props", "isc_size")):
        dt.nodes.get(f"/device-tree/{node}", {}).pop(prop, None)
    nv_spec = NVRAMBootSpec(format="chrp-v2", bank_size=0x4000, bank_count=1, common_end=0x2000)
    bank = empty_bank(nv_spec)
    dt.put(chosen, "nvram-proxy-data", bank)
    dt.put(chosen, "malum-nvram-bank", bank)  # macOS removes the one above; the kext's NVRAM controller starts from this
    dt.put(chosen, "nvram-bank-size", struct.pack("<I", 0x4000))
    dt.put(chosen, "nvram-bank-count", struct.pack("<I", 1))
    dt.put(chosen, "nvram-current-bank", struct.pack("<I", 0))
    dt.put(chosen, "nvram-total-size", struct.pack("<I", 0x4000))
    dt.set("/device-tree/memory", "reg", struct.pack("<QQ", PHYS_BASE + pa_shift, mem_size))
    set_panic_region(dt, PHYS_BASE + pa_shift + mem_size)
    dt.put(f"{chosen}/memory-map", "TrustCache", struct.pack("<QQ", TC_PA + pa_shift, tc_len))
    if rd_len:
        dt.put(chosen, "boot-ramdmg-size", struct.pack("<Q", rd_len))
        dt.put(chosen, "boot-ramdmg-extents", struct.pack("<QQ", RD_PA + pa_shift, rd_len))
        dt.put(chosen, "apfs-preboot-uuid", RD_PREBOOT_UUID)
    if root_matching:
        dt.put(chosen, "root-matching", root_matching)
    if boot_uuid:
        # iBoot supplies this. Without it kern.bootuuid fails, AppSSODaemon crashes in a loop and the login window
        # waits for it forever. XNU still picks the root volume by root-matching, which it reads first.
        if not root_matching:
            raise LayoutError("boot_uuid needs root_matching: alone it would select the root volume")
        dt.put(chosen, "boot-uuid", str(boot_uuid).upper().encode() + b"\x00")

    dt.set("/device-tree/product", "product-name", board.product_name.encode() + b"\x00")
    dt.set("/device-tree/product", "product-description", f"{board.product_name} running Project Malum".encode()
           + b"\x00")
    dt.put("/device-tree/product", "product-soc-name", b"Rockchip RK3588\x00")
    drop_product_util(dt)

    if not cpus or len(set(cpus)) != len(cpus) or not all(0 <= c <= 7 for c in cpus):
        raise LayoutError(f"cpus must be distinct RK3588 core numbers 0..7, got {cpus}")
    keep = {f"/device-tree/cpus/cpu{i}" for i in range(len(cpus))}
    for path in list(dt.children["/device-tree/cpus"]):
        if path not in keep:
            _drop(dt, path)
    for i, core in enumerate(cpus):
        node = f"/device-tree/cpus/cpu{i}"
        # reg is the virtual MPIDR's Aff0; AppleARMGICv3 reads it as the GIC affinity, which for the A76s
        # takes the gicv3_affinity patch (docs/rk3588/cpu-affinity-and-gic.md).
        dt.set(node, "reg", struct.pack("<I", core))
        dt.set(node, "cpu-id", struct.pack("<I", i))
        dt.set(node, "state", b"running\x00" if i == 0 else b"waiting\x00")
        for prop in ("timebase-frequency", "fixed-frequency"):
            dt.set(node, prop, struct.pack("<Q", TIMER_HZ))
        dt.set(node, "clock-frequency", struct.pack("<Q", A76_NOMINAL_HZ if core >= 4 else A55_NOMINAL_HZ))

    # Children of /arm-io are addressed relative to ARM_IO_BASE (PE_get_soc_base_phys needs it non-zero).
    dt.set("/device-tree/arm-io", "ranges", struct.pack("<QQQ", 0, ARM_IO_BASE, ARM_IO_SIZE))
    dt.set("/device-tree/arm-io/uart0", "reg", struct.pack("<QQ", UART2[0] - ARM_IO_BASE, UART2[1]))
    dt.set("/device-tree/arm-io/gic", "reg", struct.pack("<6Q", *(v for base, size in (GICD, GICR, GITS)
                                                                   for v in (base - ARM_IO_BASE, size))))
    for node in DROP_ARM_IO:
        _drop(dt, f"/device-tree/arm-io/{node}")
    _drop(dt, "/device-tree/port-virtual-1")
    add_interrupts(dt)
    if display:
        # IOMobileFramebuffer.framework counts the display-subsystem nodes here and looks for no framebuffer at
        # all when there are none: WindowServer then runs headless. Same node as malum_pack.py.
        path = "/device-tree/arm-io/disp0"
        dt.nodes[path] = {"name": Property("name", b"disp0\x00"),
                          "device_type": Property("device_type", b"display-subsystem\x00"),
                          "compatible": Property("compatible", b"malum,rk3588-display\x00")}
        dt.children["/device-tree/arm-io"].append(path)
        dt.children[path] = []
    blob = dt.serialize()
    if len(blob) > BA_PA - DT_PA:
        raise LayoutError(f"DeviceTree ({len(blob)} B) overlaps boot_args at {BA_PA:#x}")
    return blob


def build_boot_args(dt_len: int, mem_size: int, rd_len: int = 0, extra: str = "", pa_shift: int = 0) -> bytes:
    """XNU boot_args v2 at BA_PA: same layout as malum_pack.py, without a boot framebuffer."""
    # Without a ramdisk the loaded region still ends at RD_PA, so that it covers the RAM log between
    # boot_args and RD_PA (pack_rk3588.py --ramlog). top_kd is the same 4 MiB-rounded value as before.
    loaded_end = (RD_PA + rd_len) if rd_len else RD_PA
    top_kd = (loaded_end + 0x3F_FFFF) & ~0x3F_FFFF
    ba = bytearray(0x1000)
    struct.pack_into("<HH", ba, 0, 2, 2)
    struct.pack_into("<QQQQ", ba, 8, VIRT_BASE, PHYS_BASE + pa_shift, mem_size, top_kd + pa_shift)
    struct.pack_into("<Q", ba, 0x60, VIRT_BASE + (DT_PA - PHYS_BASE))
    struct.pack_into("<I", ba, 0x68, dt_len)
    parts = [BASE_BOOT_ARGS, extra.strip(), "rd=disk1s1 -s" if rd_len else ""]
    cmdline = " ".join(p for p in parts if p).encode()
    if len(cmdline) > 1023:  # CommandLine is char[1024] at 0x6c
        raise LayoutError(f"boot-args are {len(cmdline)} bytes; XNU's CommandLine holds at most 1023 + NUL")
    ba[0x6C:0x6C + len(cmdline)] = cmdline
    struct.pack_into("<Q", ba, 0x478, mem_size + PANIC_SIZE)  # memSizeActual, which has to be dram-size
    return bytes(ba)


def parse_region(text: str) -> tuple[int, int]:
    base, sep, size = text.partition(":")
    if not sep:
        raise argparse.ArgumentTypeError(f"expected BASE:SIZE, got {text!r}")
    return int(base, 0), int(size, 0)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--dt-in", type=Path, default=DT_IN)
    ap.add_argument("--out-dir", type=Path, default=Path("build/work/rk3588"))
    ap.add_argument("--mem-size", type=lambda s: int(s, 0), default=MEM_SIZE)
    ap.add_argument("--trustcache-len", type=lambda s: int(s, 0), required=True,
                    help="bytes of the TrustCache staged at TC_PA")
    ap.add_argument("--ramdisk-len", type=lambda s: int(s, 0), default=0)
    ap.add_argument("--reserved", type=parse_region, action="append", default=[],
                    help="firmware region BASE:SIZE from the M1 report; repeatable")
    ap.add_argument("--extra-args", default="")
    args = ap.parse_args(argv)
    try:
        check_layout(args.mem_size, args.ramdisk_len, args.reserved)
        dt_blob = build_device_tree(args.dt_in.read_bytes(), ORANGEPI_5_PLUS, args.mem_size, args.trustcache_len,
                                    args.ramdisk_len)
        ba_blob = build_boot_args(len(dt_blob), args.mem_size, args.ramdisk_len, args.extra_args)
    except LayoutError as e:
        raise SystemExit(f"rk3588_boot_data: {e}") from None
    args.out_dir.mkdir(parents=True, exist_ok=True)
    (args.out_dir / "rk3588.dt").write_bytes(dt_blob)
    (args.out_dir / "rk3588_boot_args.bin").write_bytes(ba_blob)
    print(f"[rk3588] DT {len(dt_blob)} B at {DT_PA:#x}, boot_args at {BA_PA:#x}, memory {PHYS_BASE:#x}+"
          f"{args.mem_size:#x}, ramdisk {args.ramdisk_len >> 20} MiB -> {args.out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
