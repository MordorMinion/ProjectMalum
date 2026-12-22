#!/usr/bin/env python3
"""Boot full macOS from a disk image made by build_image.py in QEMU (virtio disk, serial console).

Writes to the disk are discarded unless --keep is given. The log is written as it arrives; --until stops at a
regular expression, --type sends a line to the console when a prompt appears.
"""
from __future__ import annotations

import argparse
import re
import select
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import build_image as b

harness = b.harness
ROOT_MATCH_SYSTEM = (b"<dict><key>IOProviderClass</key><string>AppleAPFSVolume</string><key>IOPropertyMatch</key>"
                     b"<dict><key>Role</key><array><string>System</string></array></dict></dict>\0")  # as malum_pack.py


def merged_trustcache(paths: list[Path], extra: list[bytes]) -> bytes:
    """All entries in one version 2 module, launch constraints cleared, as malum_pack.py --trustcaches."""
    entries, uuid = {}, b""
    for path in paths:
        module = harness.unwrap_trustcache(path.read_bytes())
        version, count = struct.unpack_from("<I", module, 0)[0], struct.unpack_from("<I", module, 20)[0]
        size = {1: 22, 2: 24}[version]
        if len(module) != 24 + count * size:
            raise SystemExit(f"{path}: unexpected trust cache size")
        uuid = uuid or module[4:20]
        for i in range(count):
            entry = module[24 + i * size:24 + (i + 1) * size]
            entries.setdefault(entry[:20], entry[:22] + b"\0\0")
    entries.update({h: h + bytes([2, 0, 0, 0]) for h in extra})
    blob = struct.pack("<II", 1, 8) + struct.pack("<I", 2) + uuid + struct.pack("<I", len(entries))
    blob += b"".join(entries[k] for k in sorted(entries))
    if len(blob) > harness.KC_PA - harness.TC_PA:
        raise SystemExit("the merged trust cache does not fit below the kernel")
    return blob


def boot_args(dt_len: int, extra: str) -> bytes:
    blob = bytearray(harness.build_boot_args(dt_len, 0, extra))
    end = blob.index(0, 0x6C)
    line = bytes(blob[0x6C:end]).replace(b" rd=disk1s1 -s", b"")
    blob[0x6C:end] = line.ljust(end - 0x6C, b"\0")
    return bytes(blob)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--image", type=Path, default=Path("build/work/malum-nvme.img"))
    ap.add_argument("--rootfs-dir", type=Path, default=b.mac.ROOTFS)
    ap.add_argument("--extra-args", default="", help="extra XNU boot-args, e.g. -s")
    ap.add_argument("--keep", action="store_true", help="keep the writes to the image")
    ap.add_argument("--timeout", type=int, default=600)
    ap.add_argument("--until", help="stop when this regular expression matches the console")
    ap.add_argument("--ssh-port", type=int, help="forward this port of 127.0.0.1 to the guest's port 22")
    ap.add_argument("--type", action="append", default=[], help="line to type at the shell prompt; repeatable")
    ap.add_argument("--log", type=Path, default=Path("build/work/malum-nvme-boot.log"))
    args = ap.parse_args()
    tools = [args.image.with_name(n).read_bytes() for n in ("apfs_grow", "apfs_grow_xart")]
    tc = merged_trustcache(sorted(args.rootfs_dir.glob("*.trustcache")), [b.macho_adhoc.cdhash(t) for t in tools])
    dt = b.device_tree(len(tc), 0, ROOT_MATCH_SYSTEM)
    with tempfile.TemporaryDirectory() as td:
        blobs = {harness.TC_PA: tc, harness.DT_PA: dt, harness.BA_PA: boot_args(len(dt), args.extra_args)}
        cmd = b.qemu_command(Path(td), blobs, {harness.KC_PA: harness.KC_IMG}, [args.image], args.keep)
        if args.ssh_port:
            cmd += ["-netdev", f"user,id=net0,hostfwd=tcp:127.0.0.1:{args.ssh_port}-:22",
                    "-device", "virtio-net-pci,netdev=net0,disable-legacy=on,disable-modern=off"]
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out, start, typed, found = bytearray(), time.monotonic(), False, False
        try:
            with args.log.open("wb") as log:
                while time.monotonic() - start < args.timeout and proc.poll() is None and not found:
                    if select.select([proc.stdout], [], [], 1)[0]:
                        chunk = proc.stdout.read1(65536)
                        log.write(chunk)
                        log.flush()
                        out += chunk
                        found = bool(args.until and re.search(args.until.encode(), out))
                    if args.type and not typed and b" root#" in out:
                        time.sleep(1)
                        proc.stdin.write(("\n".join(args.type) + "\n").encode())
                        proc.stdin.flush()
                        typed = True
        finally:
            proc.terminate()
            proc.wait(timeout=30)
    print(f"[nvme-boot] stopped after {time.monotonic() - start:.0f} s; "
          f"{'matched' if found else 'no match'}; log {args.log}")
    return 0 if found or not args.until else 1


if __name__ == "__main__":
    sys.exit(main())
