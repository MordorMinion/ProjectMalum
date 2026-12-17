#!/usr/bin/env python3
"""Boot the RK3588 boot image (M2-M4 profile) on QEMU virt, with the RK3588's CPU affinity layout.

The image is packed by boards/rk3588-common/pack_rk3588.py from the same stage 1, EL2 stub, TrustCache,
device tree and boot_args as the board image, with only what QEMU cannot provide swapped: the UART (QEMU
virt's PL011 instead of UART2's 16550, so the kernel's console is left unpatched), the timer frequency
(62.5 MHz instead of 24 MHz) and the /arm-io window and GIC addresses. QEMU starts stage 1 at EL2 from
0x100000000, outside the region stage 1 copies to, as U-Boot's booti would from its load address.

With GICv3, QEMU virt gives vCPU n the MPIDR Aff1 = n // 16, Aff0 = n % 16, so with -smp 113 the vCPUs 0,
16, ..., 112 carry the RK3588's MPIDRs 0x000..0x700 and the redistributor region holds a frame for each vCPU.
XNU runs on vCPU 0, the stand-in for the boot A55; the other vCPUs stay off, as on the board before PSCI
CPU_ON. Exit status 0 when the single-user shell prompt appears.

Inputs are the M0 build outputs (malum-xlate/boot_vma2_qemu.py); run from the repository root.
See docs/rk3588/cpu-affinity-and-gic.md.
"""
import argparse
import struct
import subprocess
import sys
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "malum-xlate"))
sys.path.insert(0, str(REPO_ROOT / "boards" / "rk3588-common"))
import boot_vma2_qemu as harness  # noqa: E402
import pack_rk3588 as pack  # noqa: E402
import rk3588_boot_data as rk  # noqa: E402
from appledt import DeviceTree  # noqa: E402

SMP = 113  # vCPU 112 is the first with MPIDR 0x700
GICR_FRAME_BYTES = 0x20000
SHELL_PROMPT = b"localhost:/ root#"
LOAD_PA = 0x1_0000_0000  # QEMU RAM is 0x40000000 + 8 GiB


def build_device_tree(tc_len: int, rd_len: int) -> bytes:
    dt = DeviceTree(rk.build_device_tree(harness.DT_IN.read_bytes(), rk.ORANGEPI_5_PLUS, rk.MEM_SIZE, tc_len, rd_len))
    dt.set_u32("/device-tree", "clock-frequency", harness.QEMU_FREQ)
    for prop in ("timebase-frequency", "fixed-frequency"):
        dt.set("/device-tree/cpus/cpu0", prop, struct.pack("<Q", harness.QEMU_FREQ))
    dt.set("/device-tree/arm-io", "ranges", struct.pack("<QQQ", 0, harness.QEMU_ARM_IO, 0x38000000))
    dt.set("/device-tree/arm-io/uart0", "reg", struct.pack("<QQ", 0x09000000 - harness.QEMU_ARM_IO, 0x1000))
    # GICD, GICR (one frame per vCPU, from QEMU's 0x080a0000), ITS: offsets in /arm-io.
    gicr_bytes = SMP * GICR_FRAME_BYTES
    dt.set("/device-tree/arm-io/gic", "reg", struct.pack("<6Q", 0x0, 0x10000, 0xa0000, gicr_bytes, 0x80000, 0x10000))
    return dt.serialize()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--timeout", type=int, default=300, help="seconds before QEMU is stopped (default 300)")
    ap.add_argument("--log", type=Path, default=harness.WORK / "qemu_rk3588_profile.log")
    args = ap.parse_args()

    for path in (harness.DT_IN, harness.KC_IMG, harness.RD_IMG, harness.RD_TC):
        if not path.is_file():
            raise SystemExit(f"missing input {path}: see malum-xlate/README.md, Booting in QEMU")
    tc_blob = harness.build_trustcache()
    ramdisk = harness.RD_IMG.read_bytes()
    dt_blob = build_device_tree(len(tc_blob), len(ramdisk))
    boot_args = rk.build_boot_args(len(dt_blob), rk.MEM_SIZE, len(ramdisk))
    work = harness.WORK / "rk3588-qemu"
    work.mkdir(parents=True, exist_ok=True)
    stage1, plan_offset, bss_end = pack.build_stage1(pack.QEMU_VIRT, work)
    payloads = pack.standard_payloads(pack.build_el2_stub(pack.QEMU_VIRT, work), tc_blob,
                                      harness.KC_IMG.read_bytes(), dt_blob, boot_args, ramdisk)
    image = pack.pack(stage1, plan_offset, bss_end, payloads, pack.EL2_PA, pack.protected_region(rk.MEM_SIZE))
    image_path = work / "malum-rk3588-qemu.img"
    pack.write_atomically(image_path, image)

    cmd = ["qemu-system-aarch64", "-M", "virt,virtualization=on,gic-version=3", "-cpu", "cortex-a76",
           "-smp", str(SMP), "-m", "8G", "-nographic",
           "-device", f"loader,file={image_path},addr={LOAD_PA:#x},cpu-num=0,force-raw=on"]

    args.log.parent.mkdir(parents=True, exist_ok=True)
    start = time.monotonic()
    out = bytearray()
    with args.log.open("wb") as log:
        proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            while SHELL_PROMPT not in out and time.monotonic() - start < args.timeout:
                chunk = proc.stdout.read1(65536)
                if not chunk:
                    break
                out.extend(chunk)
                log.write(chunk)
        finally:
            proc.terminate()
            proc.wait(timeout=10)
            proc.stdout.close()
    reached = SHELL_PROMPT in out
    print(f"[rk3588-profile] {'shell reached' if reached else 'no shell'} after {time.monotonic() - start:.0f} s; "
          f"log {args.log}")
    return 0 if reached else 1


if __name__ == "__main__":
    sys.exit(main())
