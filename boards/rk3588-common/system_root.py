"""What a kernel needs to boot full macOS from a disk instead of the recovery ramdisk: the System volume as root
(/chosen root-matching) and one trust cache for all volumes."""
from __future__ import annotations

import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "malum-xlate"))
import boot_vma2_qemu as harness  # noqa: E402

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


def build_trustcache(rootfs_dir: Path, tools: list[Path]) -> bytes:
    """The trust cache for a system whose *.trustcache files are in rootfs_dir, plus ad hoc signed tools."""
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "bringup" / "nvme-image"))
    import macho_adhoc
    paths = sorted(rootfs_dir.glob("*.trustcache"))
    if not paths:
        raise SystemExit(f"no *.trustcache files in {rootfs_dir}")
    return merged_trustcache(paths, [macho_adhoc.cdhash(t.read_bytes()) for t in tools])
