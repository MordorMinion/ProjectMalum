#!/usr/bin/env python3
"""Build the macOS disk image on Linux, without a Mac: the volumes of malum-xlate/build_nvme_image.py, made by
macOS's own recovery environment running in QEMU.

Inputs: the outputs of `extract_ipsw.py --ramdisk --images --decrypt`, malum_xlate.py and inject_el1_shim.py.
Linux makes the partition table and copies the OS image's APFS container; recovery_build.sh then runs in
recovery (root on the ramdisk, the images as virtio disks) and adds the volumes, settings and cryptexes.
Run as root: the settings files are staged with root ownership.
"""
from __future__ import annotations

import argparse
import ipaddress
import os
import plistlib
import re
import select
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import uuid
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "malum-xlate"))
import boot_vma2_qemu as harness  # noqa: E402
import build_nvme_image as mac  # noqa: E402
import macho_adhoc  # noqa: E402
from appledt import DeviceTree  # noqa: E402

MIB = 1 << 20
EFI_TYPE = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
APFS_TYPE = "7C3457EF-0000-11AA-AA11-00306543ECAC"
EFI_MIB, ISC_MIB = 512, mac.ISC_BYTES // MIB
FILES_MIB = 1
ECAM, PCI_MMIO, PCI_MMIO_SIZE = 0x40_1000_0000, 0x1000_0000, 0x2EFF_0000
OK, FAILED = b"MALUM-IMAGE OK", b"MALUM-IMAGE FAILED"
PROMPT = b"localhost:/ root#"


def layout(size_mib: int) -> list[tuple[str, str, int, int]]:
    """(name, type, start MiB, size MiB) of the partitions; the last MiB is left for the backup GPT."""
    apfs = size_mib - 1 - EFI_MIB - ISC_MIB - 1
    if apfs < 20 * 1024:
        raise SystemExit("--size is too small: at least 24 GiB")
    return [("EFI", EFI_TYPE, 1, EFI_MIB), ("Malum", APFS_TYPE, 1 + EFI_MIB, apfs),
            ("iSC", mac.ISC_TYPE, 1 + EFI_MIB + apfs, ISC_MIB)]


def volume_name(image: Path) -> str:
    """Name of the only APFS volume in a raw container image."""
    names = set()
    with image.open("rb") as f:
        while block := f.read(4096):
            if block[32:36] == b"APSB":
                names.add(block[704:960].split(b"\0")[0].decode())
            if f.tell() > 1 << 30:
                break
    if len(names) != 1:
        raise SystemExit(f"{image}: expected one APFS volume, found {sorted(names)}")
    return names.pop()


def volume_uuid(image: Path) -> str:
    """UUID of the ramdisk's APFS volume."""
    found = set()
    with image.open("rb") as f:
        while sector := f.read(512):
            if sector[32:36] == b"APSB":
                found.add(uuid.UUID(bytes=sector[240:256]))
    if len(found) != 1:
        raise SystemExit(f"{image}: expected one APFS volume, found {len(found)}")
    return str(found.pop()).upper()


def add_to_trustcache(blob: bytes, hashes: list[bytes]) -> bytes:
    """Add SHA-256 code hashes to a one-module trust cache in harness.build_trustcache()'s container."""
    version, count = struct.unpack_from("<I", blob, 8)[0], struct.unpack_from("<I", blob, 28)[0]
    size = {1: 22, 2: 24}[version]
    if len(blob) != 32 + count * size:
        raise SystemExit("unexpected trust cache size")
    entries = {blob[32 + i * size:32 + (i + 1) * size] for i in range(count)}
    entries |= {h + bytes([2, 0, 0, 0])[:size - 20] for h in hashes}
    return blob[:28] + struct.pack("<I", len(entries)) + b"".join(sorted(entries))


def match_uuid(root_uuid: str) -> bytes:
    return (b"<dict><key>IOProviderClass</key><string>IOMedia</string><key>IOPropertyMatch</key><dict>"
            b"<key>UUID</key><string>" + root_uuid.encode() + b"</string></dict></dict>\0")


SERIAL_SHELL = {"Label": "local.malum.serialshell", "RunAtLoad": True, "KeepAlive": True,
                "ProgramArguments": ["/bin/sh", "-c", "exec /bin/bash -il </dev/console >/dev/console 2>&1"],
                "EnvironmentVariables": {"HOME": "/var/root", "TERM": "vt100"}}


def device_tree(tc_len: int, rd_len: int, root_matching: bytes) -> bytes:
    """The QEMU harness's device tree with a GICv2m and PCIe. The root volume is matched by property: disk
    numbers change with the attached disks. rd_len 0 means no ramdisk."""
    keep = harness.DROP_NODES
    harness.DROP_NODES = tuple(n for n in keep if n != "pcie")
    try:
        dt = DeviceTree(harness.build_device_tree(tc_len, rd_len))
    finally:
        harness.DROP_NODES = keep
    io, base = "/device-tree/arm-io", harness.QEMU_ARM_IO
    dt.set(io, "ranges", struct.pack("<QQQ", 0, base, ECAM + 0x1000_0000 - base))
    dt.set(f"{io}/gic", "compatible", b"ARM,gicv2\0")
    dt.set(f"{io}/gic", "reg", struct.pack("<6Q", 0, 0x1000, 0x10000, 0x2000, 0x20000, 0x1000))
    dt.set(f"{io}/pcie", "reg", struct.pack("<QQ", ECAM - base, 0x1000_0000))
    dt.set(f"{io}/pcie", "ranges", struct.pack("<IQQQ", 0x0200_0000, PCI_MMIO, PCI_MMIO - base, PCI_MMIO_SIZE))
    dt.set(f"{io}/pcie", "bus-range", struct.pack("<II", 0, 1))
    dt.set(f"{io}/pcie", "interrupt-base", struct.pack("<I", 80))  # GICv2m SPI 48
    if not rd_len:
        for prop in ("boot-ramdmg-size", "boot-ramdmg-extents", "apfs-preboot-uuid"):
            dt.nodes["/device-tree/chosen"].pop(prop, None)
    dt.put("/device-tree/chosen", "root-matching", root_matching)
    return dt.serialize()


def stage_files(work: Path, out: Path, apfs_bytes: int, cryptexes: tuple[str, str], args: argparse.Namespace,
                ssh_key: str | None) -> list[bytes]:
    """Write the tools, settings and script as a tar in a small raw disk; returns the tools' code hashes."""
    files = work / "files"
    data = files / "data"
    data.mkdir(parents=True)
    mac.provision_data(data, ssh_key, args.ip, args.hostname, args.timezone, args.dhcp)
    if args.serial_shell:
        mac.root_file(data / "Library/LaunchDaemons/local.malum.serialshell.plist", plistlib.dumps(SERIAL_SHELL))
    settings = sorted(p for p in data.rglob("*") if p.is_file())
    (files / "data.list").write_text("".join(f"{p.stat().st_mode & 0o777:o} {p.relative_to(data)}\n" for p in settings))
    macho_adhoc.build(mac.APFS_GROW_SRC, work / "apfs_grow")
    plain = (work / "apfs_grow").read_bytes()
    xart = macho_adhoc.sign(plain, "apfs_grow_xart", [mac.XART_ENTITLEMENT])
    for name, content in (("apfs_grow", plain), ("apfs_grow_xart", xart)):
        (files / name).write_bytes(content)
        (files / name).chmod(0o755)
    (files / "apfs_bytes").write_text(f"{apfs_bytes}\n")
    for name, volume in zip(("os_cryptex", "app_cryptex"), cryptexes, strict=True):
        (files / name).write_text(volume + "\n")
    shutil.copy(Path(__file__).with_name("recovery_build.sh"), files / "recovery_build.sh")
    with tarfile.open(out, "w", format=tarfile.USTAR_FORMAT) as tar:
        for p in [files / "recovery_build.sh", *sorted(files.iterdir())]:  # its name finds the disk
            if p.name != "recovery_build.sh" or not tar.getnames():
                tar.add(p, p.name)
    if out.stat().st_size > FILES_MIB * MIB:
        raise SystemExit("the settings do not fit in the files disk")
    os.truncate(out, FILES_MIB * MIB)
    return [macho_adhoc.cdhash(plain), macho_adhoc.cdhash(xart)]


def make_target(path: Path, os_image: Path, size_mib: int) -> int:
    """Partition a sparse image and copy the OS container into it; returns the APFS partition's size."""
    parts = layout(size_mib)
    with path.open("wb") as f:
        f.truncate(size_mib * MIB)
    table = "label: gpt\n" + "".join(f'start={s}MiB, size={n}MiB, type={t}, name="{name}"\n' for name, t, s, n in parts)
    subprocess.run(["sfdisk", "-q", str(path)], input=table, text=True, check=True)
    _, _, start, size = parts[1]
    if os_image.stat().st_size > size * MIB:
        raise SystemExit("--size is too small for the OS image")
    subprocess.run(["dd", f"if={os_image}", f"of={path}", "bs=1M", f"seek={start}", "conv=notrunc,sparse",
                    "status=none"], check=True)
    return size * MIB


def qemu_command(work: Path, blobs: dict[int, bytes], images: dict[int, Path], disks: list[Path],
                 keep: bool = False) -> list[str]:
    """QEMU with these blobs and files in memory and these disks; only the first disk keeps writes, if keep."""
    images = dict(images)
    cmd = ["qemu-system-aarch64", "-M", "virt,virtualization=on,gic-version=2", "-cpu", "cortex-a76", "-smp", "4",
           "-m", "4G", "-nographic", "-kernel", str(harness.build_el2())]
    for pa, blob in blobs.items():
        images[pa] = work / f"blob-{pa:x}.bin"
        images[pa].write_bytes(blob)
    for pa, path in images.items():
        cmd += ["-device", f"loader,file={path},addr={pa:#x},force-raw=on"]
    for i, disk in enumerate(disks):
        cmd += ["-drive", f"if=none,id=hd{i},file={disk},format=raw,cache=unsafe,snapshot={'off' if keep and i == 0 else 'on'}",
                "-device", f"virtio-blk-pci,drive=hd{i},disable-legacy=on,disable-modern=off"]
    return cmd


def run_recovery(work: Path, tc: bytes, disks: list[Path], log: Path, timeout: int) -> bool:
    rd_len = harness.RD_IMG.stat().st_size
    dt = device_tree(len(tc), rd_len, match_uuid(volume_uuid(harness.RD_IMG)))
    blobs = {harness.TC_PA: tc, harness.DT_PA: dt, harness.BA_PA: harness.build_boot_args(len(dt), rd_len, "")}
    cmd = qemu_command(work, blobs, {harness.KC_PA: harness.KC_IMG, harness.RD_PA: harness.RD_IMG}, disks, keep=True)
    commands = ["mount_tmpfs -s 64m /mnt1; cd /mnt1; F=",  # the disks appear some seconds after the shell
                "while [ -z $F ]; do sleep 3; for d in /dev/rdisk?; do",
                "dd if=$d bs=512 count=1 2>/dev/null >h",
                "grep -aq recovery_build h && F=$d; done; done; sleep 5",
                f"pax -r -f $F && sh recovery_build.sh || echo {FAILED.decode()}"]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out, sent, shown, end = bytearray(), False, 0, time.monotonic() + timeout
    try:
        with log.open("wb") as f:
            while time.monotonic() < end and proc.poll() is None:
                if select.select([proc.stdout], [], [], 1)[0]:
                    chunk = proc.stdout.read1(65536)
                    f.write(chunk)
                    f.flush()
                    out += chunk
                    lines = re.findall(rb"^\[image\] [^\r\n]*(?=\r*\n)", out, re.M)
                    for line in lines[shown:]:
                        print(time.strftime("%H:%M:%S"), line.decode(errors="replace"), flush=True)
                    shown = len(lines)
                if not sent and PROMPT in out:
                    time.sleep(1)
                    proc.stdin.write(("\n".join(commands) + "\n").encode())
                    proc.stdin.flush()
                    sent = True
                if re.search(rb"^" + OK, out, re.M):
                    return True
                if re.search(rb"^" + FAILED, out, re.M):
                    return False
    finally:
        proc.terminate()
        proc.wait(timeout=30)
    return False


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--rootfs-dir", type=Path, default=mac.ROOTFS)
    ap.add_argument("--out", type=Path, default=Path("build/work/malum-nvme.img"))
    ap.add_argument("--size", type=int, default=48, help="image size in GiB; the SSD can be larger")
    ap.add_argument("--root-ssh-key", type=Path, help="OpenSSH public key for root login (enables sshd)")
    ap.add_argument("--hostname")
    ap.add_argument("--timezone")
    ap.add_argument("--ip", type=ipaddress.IPv4Interface, help="static en0 address, e.g. 10.0.2.250/24")
    ap.add_argument("--dhcp", action="store_true",
                    help="request an address for en0 at every start: for the RK3588's RTL8125 driver")
    ap.add_argument("--serial-shell", action="store_true",
                    help="root shell on the serial console, WITHOUT a password: for bring-up of boards that have no "
                         "working network yet; anyone at the serial port is root")
    ap.add_argument("--timeout", type=int, default=3600, help="seconds for the recovery run")
    args = ap.parse_args()
    if args.ip and args.dhcp:
        raise SystemExit("--ip and --dhcp exclude each other")
    if os.geteuid() != 0:
        raise SystemExit("run as root: the settings files get root ownership")
    ssh_key = args.root_ssh_key.read_text().strip() if args.root_ssh_key else None
    if ssh_key is not None and ("\n" in ssh_key or not ssh_key.startswith(("ssh-", "ecdsa-", "sk-"))):
        raise SystemExit(f"{args.root_ssh_key} is not a single OpenSSH public key")
    if args.hostname and not re.fullmatch(r"[A-Za-z0-9-]{1,63}", args.hostname):
        raise SystemExit("--hostname must be letters, digits and hyphens")
    if args.timezone and not re.fullmatch(r"[A-Za-z0-9_+-]+(/[A-Za-z0-9_+-]+)*", args.timezone):
        raise SystemExit("--timezone must be a zone name like America/Chicago")
    os_image, os_cryptex, app_cryptex = (args.rootfs_dir / n for n in (mac.OS_DMG, mac.SYSTEMOS_DMG, mac.APPOS_DMG))
    for path in (os_image, os_cryptex, app_cryptex, harness.RD_IMG, harness.RD_TC, harness.KC_IMG, harness.DT_IN):
        if not path.is_file():
            raise SystemExit(f"missing {path}: run extract_ipsw.py --ramdisk --images --decrypt first")
    if args.out.exists():
        raise SystemExit(f"{args.out} exists; remove it first")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    part, log = args.out.with_name(args.out.name + ".part"), args.out.with_suffix(".log")
    with tempfile.TemporaryDirectory(dir=args.out.parent) as td:
        work = Path(td)
        apfs_bytes = make_target(part, os_image, args.size * 1024)
        files = work / "files.img"
        hashes = stage_files(work, files, apfs_bytes, (volume_name(os_cryptex), volume_name(app_cryptex)), args, ssh_key)
        ok = run_recovery(work, add_to_trustcache(harness.build_trustcache(), hashes),
                          [part, os_cryptex, app_cryptex, files], log, args.timeout)
        for name in ("apfs_grow", "apfs_grow_xart"):  # malum_pack.py --extra-bins puts them in the trust cache
            shutil.copy(work / "files" / name, args.out.with_name(name))
    if not ok:
        print(f"[nvme-image] recovery did not finish; see {log}")
        return 1
    part.rename(args.out)
    print(f"[nvme-image] {args.out} is ready; log {log}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
