#!/usr/bin/env python3
"""bringup/nvme-image: the ad hoc signature with entitlements, trust cache merging, partition layout and boot-args.
The full build and boot need Apple's images and take about half an hour; see bringup/nvme-image/README.md."""
from __future__ import annotations

import hashlib
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "bringup" / "nvme-image"))
import boot_image  # noqa: E402
import build_image  # noqa: E402
import macho_adhoc  # noqa: E402

try:
    macho_adhoc.find_ld64()
    HAVE_LD64 = True
except SystemExit:
    HAVE_LD64 = False


def module(version: int, hashes: list[bytes], constraint: int = 0) -> bytes:
    tail = bytes([2, 0]) + (bytes([constraint, 0]) if version == 2 else b"")
    return struct.pack("<I", version) + b"U" * 16 + struct.pack("<I", len(hashes)) + b"".join(h + tail for h in hashes)


@unittest.skipUnless(HAVE_LD64, "needs clang and ld64.lld")
class Signature(unittest.TestCase):
    def test_entitlements_signature_is_consistent(self):
        with tempfile.TemporaryDirectory() as td:
            macho_adhoc.build(REPO_ROOT / "malum-xlate" / "apfs_grow.c", Path(td) / "tool")
            plain = (Path(td) / "tool").read_bytes()
        key = "com.apple.private.apfs.xart"
        signed = macho_adhoc.sign(plain, "tool_x", [key])
        base, size = struct.unpack_from("<II", signed, macho_adhoc._signature_command(signed) + 8)
        self.assertEqual(base + size, len(signed))
        linkedit = next(o for c, o in macho_adhoc._load_commands(signed)
                        if c == macho_adhoc.LC_SEGMENT_64 and signed[o + 8:o + 18] == b"__LINKEDIT")
        self.assertEqual(sum(struct.unpack_from("<QQ", signed, linkedit + 40)), len(signed))
        magic, _, count = struct.unpack_from(">III", signed, base)
        self.assertEqual(magic, 0xFADE0CC0)
        blobs = {}
        for i in range(count):
            slot, off = struct.unpack_from(">II", signed, base + 12 + 8 * i)
            blobs[slot] = signed[base + off:base + off + struct.unpack_from(">I", signed, base + off + 4)[0]]
        cd = blobs[0]
        hash_off, ident_off, special, pages, limit = struct.unpack_from(">IIIII", cd, 16)
        self.assertEqual(limit, base)
        self.assertEqual(cd[ident_off:ident_off + 7], b"tool_x\0")
        for i in range(pages):
            page = signed[i * 4096:min((i + 1) * 4096, limit)]
            self.assertEqual(cd[hash_off + 32 * i:hash_off + 32 * i + 32], hashlib.sha256(page).digest())
        for slot in (2, 5, 7):
            at = hash_off - 32 * slot
            self.assertLessEqual(slot, special)
            self.assertEqual(cd[at:at + 32], hashlib.sha256(blobs[slot]).digest())
        self.assertEqual(plistlib.loads(blobs[5][8:]), {key: True})
        self.assertIn(key.encode() + b"\x01\x01\xff", blobs[7])
        self.assertEqual(macho_adhoc.cdhash(signed), hashlib.sha256(cd).digest()[:20])
        self.assertNotEqual(macho_adhoc.cdhash(signed), macho_adhoc.cdhash(plain))


class TrustCache(unittest.TestCase):
    A, B, C = b"a" * 20, b"b" * 20, b"c" * 20

    def test_add_keeps_entries_sorted_and_unique(self):
        for version, size in ((1, 22), (2, 24)):
            blob = struct.pack("<II", 1, 8) + module(version, [self.A, self.C])
            out = build_image.add_to_trustcache(blob, [self.B, self.A])
            self.assertEqual(struct.unpack_from("<I", out, 28)[0], 3)
            self.assertEqual([out[32 + i * size:52 + i * size] for i in range(3)], [self.A, self.B, self.C])

    def test_merge_clears_constraints(self):
        with tempfile.TemporaryDirectory() as td:
            paths = [Path(td) / "1", Path(td) / "2"]
            paths[0].write_bytes(module(2, [self.C], constraint=7))
            paths[1].write_bytes(module(1, [self.A, self.C]))
            with mock.patch.object(boot_image.harness, "unwrap_trustcache", lambda raw: raw):
                out = boot_image.system_root.merged_trustcache(paths, [self.B])
        self.assertEqual(struct.unpack_from("<I", out, 28)[0], 3)
        self.assertEqual(out[32:], b"".join(h + bytes([2, 0, 0, 0]) for h in (self.A, self.B, self.C)))


class Layout(unittest.TestCase):
    def test_partitions_are_adjacent_and_leave_the_backup_table(self):
        parts = build_image.layout(48 * 1024)
        end = 1
        for _, _, start, size in parts:
            self.assertEqual(start, end)
            end = start + size
        self.assertEqual(end, 48 * 1024 - 1)
        with self.assertRaises(SystemExit):
            build_image.layout(16 * 1024)

    @unittest.skipUnless(shutil.which("sfdisk"), "needs sfdisk")
    def test_target_holds_the_os_container(self):
        with tempfile.TemporaryDirectory() as td:
            source, target = Path(td) / "os.dmg", Path(td) / "t.img"
            source.write_bytes(b"NXSB" * 1024)
            size = build_image.make_target(target, source, 24 * 1024)
            _, _, start, mib = build_image.layout(24 * 1024)[1]
            self.assertEqual(size, mib << 20)
            with target.open("rb") as f:
                f.seek(start << 20)
                self.assertEqual(f.read(4096), source.read_bytes())
            listing = subprocess.run(["sfdisk", "-d", str(target)], check=True, capture_output=True, text=True).stdout
        for type_guid in (build_image.EFI_TYPE, build_image.APFS_TYPE, build_image.mac.ISC_TYPE):
            self.assertIn(type_guid, listing)

    def test_boot_args_without_the_ramdisk(self):
        for extra in ("", "-s"):
            blob = boot_image.boot_args(0x1000, extra)
            self.assertEqual(len(blob), 0x1000)
            line = blob[0x6C:blob.index(0, 0x6C)].decode()
            self.assertNotIn("rd=", line)
            self.assertEqual(line.split().count("-s"), 1 if extra else 0)


class NetworkSetup(unittest.TestCase):
    def script(self, **options) -> str:
        with tempfile.TemporaryDirectory() as td, mock.patch("os.chown"):
            build_image.mac.provision_data(Path(td), None, None, "malum", None, **options)
            plist = plistlib.loads((Path(td) / "Library/LaunchDaemons/local.malum.netsetup.plist").read_bytes())
        return plist["ProgramArguments"][2]

    def test_dhcp_only_on_request(self):
        self.assertNotIn("ipconfig", self.script())
        self.assertIn("; /usr/sbin/ipconfig set en0 DHCP;", self.script(dhcp=True))


if __name__ == "__main__":
    unittest.main()
