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
CPU_ON. With --a76 (M5) it runs on vCPUs 64, 80, 96 and 112 instead, the A76 MPIDRs 0x400..0x700, after the
stub's hand-off from vCPU 0. Exit status 0 when the single-user shell prompt appears (with --a76, also all
four kernel CPUs online).

Inputs are the M0 build outputs (malum-xlate/boot_vma2_qemu.py); run from the repository root.
See docs/rk3588/cpu-affinity-and-gic.md.
"""
import argparse
import select
import dataclasses
import struct
import subprocess
import sys
import tempfile
import time
from collections import Counter
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "malum-xlate"))
sys.path.insert(0, str(REPO_ROOT / "boards" / "rk3588-common"))
import boot_vma2_qemu as harness  # noqa: E402
import pack_rk3588 as pack  # noqa: E402
import rk3588_boot_data as rk  # noqa: E402
from appledt import DeviceTree  # noqa: E402

SMP = 113  # vCPU 112 is the first with MPIDR 0x700
UBOOT = Path("/usr/lib/u-boot/qemu_arm64/u-boot.bin")
QEMU_NVME_BAR = 0x1008_0000  # where that U-Boot puts the first -device nvme
QEMU_XHCI_BAR = 0x1008_4000  # and the qemu-xhci after it
GICR_FRAME_BYTES = 0x20000
SHELL_PROMPT = b"localhost:/ root#"
LOAD_PA = 0x1_0000_0000  # QEMU RAM is 0x40000000 + 8 GiB


def build_device_tree(tc_len: int, rd_len: int, cpus: tuple[int, ...] = rk.A55_CORES,
                      root_matching: bytes | None = None, mem_size: int = rk.MEM_SIZE, pa_shift: int = 0) -> bytes:
    dt = DeviceTree(rk.build_device_tree(harness.DT_IN.read_bytes(), rk.ORANGEPI_5_PLUS, mem_size, tc_len, rd_len,
                                         cpus=cpus, root_matching=root_matching, pa_shift=pa_shift))
    dt.set_u32("/device-tree", "clock-frequency", harness.QEMU_FREQ)
    for node in dt.children["/device-tree/cpus"]:
        for prop in ("timebase-frequency", "fixed-frequency"):
            dt.set(node, prop, struct.pack("<Q", harness.QEMU_FREQ))
    dt.set("/device-tree/arm-io", "ranges", struct.pack("<QQQ", 0, harness.QEMU_ARM_IO, 0x38000000))
    dt.set("/device-tree/arm-io/uart0", "reg", struct.pack("<QQ", 0x09000000 - harness.QEMU_ARM_IO, 0x1000))
    # GICD, GICR (one frame per vCPU, from QEMU's 0x080a0000), ITS: offsets in /arm-io. With the A76s the
    # region starts at vCPU 64's frame: as on the board, no frame then has an affinity whose Aff0 is the core
    # number (vCPUs 4..7 would), so a lookup that compares the wrong affinity field fails as it does there.
    first = cpus[0] * 16 if cpus[0] >= 4 else 0
    gicr = (0xa0000 + first * GICR_FRAME_BYTES, (SMP - first) * GICR_FRAME_BYTES)
    dt.set("/device-tree/arm-io/gic", "reg", struct.pack("<6Q", 0x0, 0x10000, *gicr, 0x80000, 0x10000))
    return dt.serialize()


RING_MAX_LOST = 16  # --a76: bytes the ring may lack (see check_ring)


def check_ring(monitor: Path, dump: Path, console: bytes, concurrent: bool = False, pa_shift: int = 0) -> bool:
    """Save the RAM log through the QEMU monitor and compare its text with the serial console output.

    concurrent: the kernel runs on several CPUs. A stub print on one (EL2 trap) can then overlap a kernel
    console print on another; the kernel cannot serialise them, so their characters interleave in a different
    order in the ring and on the UART, and the ring can lose one when both read the same write index. The
    check is then that the ring holds no byte the console lacks, lacks at most RING_MAX_LOST bytes, and
    reaches the shell prompt."""
    import socket
    dump.unlink(missing_ok=True)
    with socket.socket(socket.AF_UNIX) as sock:
        sock.connect(str(monitor))
        sock.sendall(f"pmemsave {pack.RAMLOG_HEADER_PA + pa_shift:#x} {0x1000 + pack.console_16550.RING_BYTES:#x} \"{dump}\"\n"
                     .encode())
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline and not (dump.is_file() and dump.stat().st_size == 0x101000):
            time.sleep(0.5)
        time.sleep(0.5)
    data = dump.read_bytes()
    index = struct.unpack_from("<I", data, 0xFFC)[0]
    # The kernel calls the console's init entry, which in ring mode appends its w0 (0 here): drop NULs.
    ring = data[0x1000:0x1000 + index]
    text = ring.replace(b"\x00", b"")
    start = console.find(text[:64])
    # The kernel may print more after the prompt: the ring can run ahead of the captured console.
    common = len(console) - start
    same = start >= 0 and console[start:start + len(text)] == text[:common]
    verdict = "equals the console from the stub banner on" if same else "DIFFERS from the console"
    if concurrent and not same and start >= 0:
        prompt_end = text.rfind(SHELL_PROMPT) + len(SHELL_PROMPT)
        cut = console.find(SHELL_PROMPT, start)
        ring_part, console_part = Counter(text[:prompt_end]), Counter(console[start:cut + len(SHELL_PROMPT)])
        extra, lost = sum((ring_part - console_part).values()), sum((console_part - ring_part).values())
        same = prompt_end > len(SHELL_PROMPT) and cut >= 0 and extra == 0 and lost <= RING_MAX_LOST
        verdict = (f"{'matches' if same else 'DIFFERS from'} the console up to interleaving "
                   f"(bytes extra {extra}, lost {lost}, limit {RING_MAX_LOST})")
    ok = data.startswith(pack.RAMLOG_MAGIC) and index > 1000 and same
    print(f"[rk3588-profile] RAM log: magic={'ok' if data.startswith(pack.RAMLOG_MAGIC) else 'missing'} "
          f"index={index} stray NULs={len(ring) - len(text)} {verdict}")
    return ok


def dump_monitor(monitor: Path, dump: Path) -> str:
    """Save the monitor core's log through the QEMU monitor and return its text."""
    import socket
    dump.unlink(missing_ok=True)
    with socket.socket(socket.AF_UNIX) as sock:
        sock.connect(str(monitor))
        sock.sendall(f"pmemsave {pack.MONITOR_PA:#x} {pack.MONITOR_BYTES:#x} \"{dump}\"\n".encode())
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline and not (dump.is_file() and dump.stat().st_size == pack.MONITOR_BYTES):
            time.sleep(0.5)
        time.sleep(0.5)
    return dump.read_bytes().split(b"\0", 1)[0].decode(errors="replace")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--timeout", type=int, default=300, help="seconds before QEMU is stopped (default 300)")
    ap.add_argument("--log", type=Path, default=harness.WORK / "qemu_rk3588_profile.log")
    ap.add_argument("--monitor", action="store_true",
                    help="with --ramlog: start the EL2 monitor core and print its log at the end")
    ap.add_argument("--monitor-coresight", type=lambda v: [int(x, 0) for x in v.split(",")], default=None,
                    metavar="DEBUG_PA,CSPMU_PA",
                    help="CoreSight blocks for the monitor's PC samples (QEMU has none: an unmapped address "
                         "exercises the monitor's fault path)")
    ap.add_argument("--secure-gic", action="store_true",
                    help="with --ramlog: act like the RK3588's GIC (security enabled), where the kernel cannot put "
                         "the timer PPIs in Group 0: the monitor core keeps them in Group 1, so the timer is an IRQ")
    ap.add_argument("--no-timer-irq-patch", action="store_true",
                    help="leave out gicv3_timer_irq (with --secure-gic this reproduces the board's IRQ storm)")
    ap.add_argument("--heartbeat", type=int, default=0,
                    help="stub heartbeat interval in seconds (timer and GIC state; traps WFI); 0 = none")
    ap.add_argument("--a76", action="store_true",
                    help="M5: run the kernel on the A76 MPIDRs (vCPUs 64, 80, 96, 112) with the gicv3_affinity patch")
    ap.add_argument("--el1-fault-at", type=lambda v: int(v, 0), action="append", default=[], metavar="VA",
                    help="test aid for el1_fatal_report (with --ramlog): replace the kernel instruction at VA with "
                         "udf #0; repeatable")
    ap.add_argument("--ramlog", action="store_true",
                    help="pack with the RAM log (PL011 variant) and check, once the shell is reached, that the ring "
                         "in guest memory holds the same text as the serial console")
    ap.add_argument("--kernel", type=Path, default=harness.KC_IMG, help="translated kernel to pack")
    ap.add_argument("--nvme", type=Path, metavar="IMAGE",
                    help="attach IMAGE as an NVMe drive (writes are discarded) and boot through QEMU's U-Boot, which "
                         "leaves the controller configured as on the board; needs a build_malum_kext.py --nvme-only "
                         "kernel")
    ap.add_argument("--system-root", type=Path, metavar="DIR",
                    help="with --nvme: boot full macOS from IMAGE, as pack_rk3588.py --system-root")
    ap.add_argument("--trust-tool", type=Path, action="append", default=[])
    ap.add_argument("--until", default=SHELL_PROMPT.decode(), help="console text that means success")
    ap.add_argument("--high-memory", action="store_true",
                    help="as pack_rk3588.py --high-memory, with 4 GiB (QEMU has 8 GiB of RAM here)")
    ap.add_argument("--type", action="append", default=[], metavar="LINE",
                    help="with --nvme: type LINE at the first root prompt; repeatable")
    ap.add_argument("--usb", type=Path, metavar="IMAGE",
                    help="with --nvme: a USB 3 controller with a keyboard and IMAGE as a USB disk (writes are "
                         "discarded), left running by U-Boot, which starts the kernel with go instead of booti")
    ap.add_argument("--gdb", action="store_true", help="QEMU's gdb server on localhost:1234")
    args = ap.parse_args()

    if (args.system_root or args.usb) and not args.nvme:
        ap.error("--system-root and --usb need --nvme")
    success = args.until.encode()
    shift, mem_size, load_pa = ((rk.HIGH_SHIFT, 0x1_0000_0000, 0x6000_0000) if args.high_memory
                                else (0, rk.MEM_SIZE, LOAD_PA))
    for path in (harness.DT_IN, args.kernel, harness.RD_IMG, harness.RD_TC):
        if not path.is_file():
            raise SystemExit(f"missing input {path}: see malum-xlate/README.md, Booting in QEMU")
    tc_blob = (pack.system_root.build_trustcache(args.system_root, args.trust_tool) if args.system_root
               else harness.build_trustcache())
    ramdisk = None if args.system_root else harness.RD_IMG.read_bytes()
    rd_len = len(ramdisk or b"")
    dt_blob = build_device_tree(len(tc_blob), rd_len, rk.A76_CORES if args.a76 else rk.A55_CORES,
                                pack.system_root.ROOT_MATCH_SYSTEM if args.system_root else None, mem_size, shift)
    boot_args = rk.build_boot_args(len(dt_blob), mem_size, rd_len,
                                   f"malum_nvme_bar={QEMU_NVME_BAR:#x} malum_epoch={int(time.time()):#x}"
                                   + (f" malum_xhci_bar={QEMU_XHCI_BAR:#x}" if args.usb else "")
                                   if args.nvme else "", shift)
    if args.usb and ramdisk is not None:  # the USB disk comes before the ramdisk
        assert boot_args.count(b"rd=disk1s1") == 1
        boot_args = boot_args.replace(b"rd=disk1s1", b"rd=disk2s1")
    harness.WORK.mkdir(parents=True, exist_ok=True)
    # One directory per run, so that several can run at the same time; removed when `work_dir` goes away.
    work_dir = tempfile.TemporaryDirectory(prefix="rk3588-qemu-", dir=harness.WORK)
    work = Path(work_dir.name)
    stage1, plan_offset, bss_end = pack.build_stage1(pack.QEMU_VIRT, work)
    kernel = args.kernel.read_bytes()
    if not args.no_timer_irq_patch:
        kernel = pack.gicv3_timer_irq.patch_image(kernel)
    if args.a76:
        kernel = pack.gicv3_affinity.patch_image(kernel)
    for va in args.el1_fault_at:
        offset = va - pack.gicv3_timer_irq.VIRT_BASE
        if not 0 <= offset <= len(kernel) - 4 or offset % 4:
            raise SystemExit(f"--el1-fault-at {va:#x} is not an instruction in the kernel image")
        kernel = kernel[:offset] + bytes(4) + kernel[offset + 4:]  # udf #0
    if args.ramlog:
        kernel = pack.el1_fatal_report.patch_image(kernel)
        kernel = pack.console_16550.patch_image_ring(kernel, pack.kernel_va(pack.RAMLOG_TEXT_PA), uart="pl011")
    target = pack.a76(pack.QEMU_VIRT) if args.a76 else pack.QEMU_VIRT
    if args.monitor_coresight:
        target = dataclasses.replace(target, debug_pa=args.monitor_coresight[0], cspmu_pa=args.monitor_coresight[1])
    monitor_on = args.ramlog and (args.monitor or args.secure_gic)
    stub = pack.build_el2_stub(target, work, ramlog=args.ramlog, heartbeat_s=args.heartbeat or None,
                               monitor=monitor_on, force_group1=args.secure_gic, pa_shift=shift)
    payloads = pack.standard_payloads(stub, tc_blob,
                                      kernel, dt_blob, boot_args, ramdisk)
    if args.ramlog:
        payloads.append(pack.ramlog_payload())
    if monitor_on:
        payloads.append(pack.monitor_payload())
    image = pack.pack(stage1, plan_offset, bss_end, pack.shift_payloads(payloads, shift), pack.EL2_PA + shift,
                      pack.protected_region(mem_size, shift))
    image_path = work / "malum-rk3588-qemu.img"
    pack.write_atomically(image_path, image)

    cmd = ["qemu-system-aarch64", "-M", "virt,virtualization=on,gic-version=3", "-cpu", "cortex-a76",
           "-smp", str(SMP), "-m", "8G", "-nographic",
           "-device", f"loader,file={image_path},addr={load_pa:#x},cpu-num=0,force-raw=on"]
    if args.nvme:
        cmd[-1] = f"loader,file={image_path},addr={load_pa:#x},force-raw=on"
        cmd += ["-bios", str(UBOOT), "-drive", f"if=none,id=nvm,file={args.nvme},format=raw,snapshot=on",
                "-device", "nvme,drive=nvm,serial=malum-test"]
    if args.usb:
        cmd += ["-device", "qemu-xhci,id=xhci", "-device", "usb-kbd,bus=xhci.0",
                "-drive", f"if=none,id=stick,file={args.usb},format=raw,snapshot=on",
                "-device", "usb-storage,bus=xhci.0,drive=stick"]
    if args.gdb:
        cmd.append("-s")
    monitor = work / "monitor.sock"
    if args.ramlog:
        monitor.unlink(missing_ok=True)
        cmd += ["-monitor", f"unix:{monitor},server,nowait"]

    start_line = f"go {load_pa:#x}\r" if args.usb else f"booti {load_pa:#x} - ${{fdtcontroladdr}}\r"
    uboot = [(b"autoboot", b"\r"),
             (b"=> ", (b"usb start; pci bar 0.3.0; " if args.usb else b"") +
              b"pci enum; nvme scan; nvme info; pci bar 0.2.0; echo READY-$?\r"),
             (b"READY-0", start_line.encode()),
             (b" root#", "".join(line + "\r" for line in args.type).encode())] if args.nvme else []
    ring_ok = False
    args.log.parent.mkdir(parents=True, exist_ok=True)
    start = time.monotonic()
    out = bytearray()
    with args.log.open("wb") as log:
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            while success not in out and time.monotonic() - start < args.timeout:
                # Wait at most 1 s for output, so a silent (stuck) kernel still ends at --timeout.
                if not select.select([proc.stdout], [], [], 1.0)[0]:
                    continue
                chunk = proc.stdout.read1(65536)
                if not chunk:
                    break
                out.extend(chunk)
                log.write(chunk)
                log.flush()
                if uboot and uboot[0][0] in out:
                    proc.stdin.write(uboot.pop(0)[1])
                    proc.stdin.flush()
            if args.ramlog and success in out:
                ring_ok = check_ring(monitor, work / "ramlog.bin", bytes(out), concurrent=args.a76, pa_shift=shift)
            if monitor_on:
                text = dump_monitor(monitor, work / "monitor.bin")
                lines = text.splitlines()
                print(f"[rk3588-profile] monitor log: {len(lines)} lines, "
                      f"magic {'ok' if text.startswith(pack.MONITOR_MAGIC.decode()) else 'MISSING'}")
                print("\n".join(lines[:4] + (["..."] if len(lines) > 7 else []) + lines[max(4, len(lines) - 3):]))
        finally:
            proc.terminate()
            proc.wait(timeout=10)
            proc.stdout.close()
    reached = success in out and (not args.ramlog or ring_ok)
    if args.a76:
        online = out.count(b"[EL2 SMP] Secondary CPU online")
        print(f"[rk3588-profile] kernel CPUs entered: {online} of {len(rk.A76_CORES)}")
        reached = reached and online == len(rk.A76_CORES)
    print(f"[rk3588-profile] {'shell reached' if reached else 'no shell'} after {time.monotonic() - start:.0f} s; "
          f"log {args.log}")
    return 0 if reached else 1


if __name__ == "__main__":
    sys.exit(main())
