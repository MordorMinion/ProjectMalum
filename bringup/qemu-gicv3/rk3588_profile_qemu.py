#!/usr/bin/env python3
"""Boot the RK3588 M2-M4 profile on QEMU virt, with the RK3588's CPU affinity layout.

The device tree and boot_args come from boards/rk3588-common/rk3588_boot_data.py (one CPU at MPIDR 0x000,
the RK3588 memory size, no PL031, the same dropped devices); only what QEMU cannot provide is retargeted:
the timer frequency (62.5 MHz instead of 24 MHz) and the /arm-io window, UART and GIC addresses. With
GICv3, QEMU virt gives vCPU n the MPIDR Aff1 = n // 16, Aff0 = n % 16, so with -smp 113 the vCPUs 0, 16,
..., 112 carry the RK3588's MPIDRs 0x000..0x700 and the redistributor region holds a frame for each vCPU.
XNU runs on vCPU 0, the stand-in for the boot A55; the other vCPUs stay off, as on the board before PSCI
CPU_ON. Exit status 0 when the single-user shell prompt appears.

Uses the inputs and helpers of malum-xlate/boot_vma2_qemu.py; run from the repository root.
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
import rk3588_boot_data as rk  # noqa: E402
from appledt import DeviceTree  # noqa: E402

SMP = 113  # vCPU 112 is the first with MPIDR 0x700
GICR_FRAME_BYTES = 0x20000
SHELL_PROMPT = b"localhost:/ root#"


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
    el2 = harness.build_el2()
    tc_blob = harness.build_trustcache()
    rd_len = harness.RD_IMG.stat().st_size
    dt_blob = build_device_tree(len(tc_blob), rd_len)
    if len(dt_blob) > harness.BA_PA - harness.DT_PA:
        raise SystemExit(f"DeviceTree ({len(dt_blob)} B) overlaps boot_args at {harness.BA_PA:#x}")
    work = harness.WORK
    blobs = {work / "rk3588_profile.tc": tc_blob, work / "rk3588_profile.dt": dt_blob,
             work / "rk3588_profile_boot_args.bin": rk.build_boot_args(len(dt_blob), rk.MEM_SIZE, rd_len)}
    for path, blob in blobs.items():
        path.write_bytes(blob)
    tc_path, dt_path, ba_path = blobs

    cmd = ["qemu-system-aarch64", "-M", "virt,virtualization=on,gic-version=3", "-cpu", "cortex-a76",
           "-smp", str(SMP), "-m", "4G", "-nographic", "-kernel", str(el2)]
    for pa, path in ((harness.TC_PA, tc_path), (harness.KC_PA, harness.KC_IMG), (harness.DT_PA, dt_path),
                     (harness.BA_PA, ba_path), (harness.RD_PA, harness.RD_IMG)):
        cmd += ["-device", f"loader,file={path},addr={pa:#x},force-raw=on"]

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
