"""Build malum-xlate/apfs_grow.c for macOS on Linux (clang and ld64.lld) and sign it ad hoc with entitlements.

ld64.lld signs ad hoc but cannot add entitlements, which apfs_grow_xart needs (com.apple.private.apfs.xart).
"""
from __future__ import annotations

import hashlib
import plistlib
import shutil
import struct
import subprocess
from pathlib import Path

LC_SEGMENT_64, LC_CODE_SIGNATURE = 0x19, 0x1D
PAGE = 4096
TBD = """--- !tapi-tbd
tbd-version: 4
targets: [ arm64-macos, arm64e-macos ]
install-name: '/usr/lib/libSystem.B.dylib'
exports:
  - targets: [ arm64-macos, arm64e-macos ]
    symbols: [ _dlopen, _dlsym, _dlerror, _printf, _strcmp, _mach_task_self_, dyld_stub_binder,
               ___stack_chk_fail, ___stack_chk_guard ]
...
"""


def find_ld64() -> str:
    found = shutil.which("ld64.lld") or next((str(p) for p in sorted(Path("/usr/lib").glob("llvm-*/bin/ld64.lld"))), None)
    if not found or not shutil.which("clang"):
        raise SystemExit("clang and ld64.lld not found (packages: clang, lld)")
    return found


def build(source: Path, out: Path) -> None:
    obj, tbd = out.with_suffix(".o"), out.with_name("libSystem.tbd")
    tbd.write_text(TBD)
    subprocess.run(["clang", "-target", "arm64-apple-macos13", "-O2", "-ffreestanding", "-c", str(source), "-o",
                    str(obj)], check=True)
    subprocess.run([find_ld64(), "-arch", "arm64", "-platform_version", "macos", "13.0", "13.0", "-adhoc_codesign",
                    "-o", str(out), str(obj), str(tbd)], check=True)


def _load_commands(macho: bytes):
    if struct.unpack_from("<I", macho, 0)[0] != 0xFEEDFACF:
        raise ValueError("not a 64-bit little-endian Mach-O")
    off = 32
    for _ in range(struct.unpack_from("<I", macho, 16)[0]):
        cmd, size = struct.unpack_from("<II", macho, off)
        yield cmd, off
        off += size


def _signature_command(macho: bytes) -> int:
    off = next((o for c, o in _load_commands(macho) if c == LC_CODE_SIGNATURE), None)
    if off is None:
        raise ValueError("no LC_CODE_SIGNATURE")
    return off


def cdhash(macho: bytes) -> bytes:
    """The 20-byte hash that a trust cache lists."""
    base = struct.unpack_from("<I", macho, _signature_command(macho) + 8)[0]
    for i in range(struct.unpack_from(">I", macho, base + 8)[0]):
        blob = base + struct.unpack_from(">II", macho, base + 12 + 8 * i)[1]
        magic, length = struct.unpack_from(">II", macho, blob)
        if magic == 0xFADE0C02:
            return hashlib.sha256(macho[blob:blob + length]).digest()[:20]
    raise ValueError("no CodeDirectory")


def _der(tag: int, body: bytes) -> bytes:
    if len(body) > 127:
        raise ValueError("entitlements too long for this encoder")
    return bytes([tag, len(body)]) + body


def _entitlements_der(keys: list[str]) -> bytes:
    entries = b"".join(_der(0x30, _der(0x0C, k.encode()) + _der(0x01, b"\xff")) for k in sorted(keys))
    return _der(0x70, _der(0x02, b"\x01") + _der(0xB0, entries))


def sign(macho: bytes, identifier: str, entitlements: list[str]) -> bytes:
    """Replace the ad hoc signature with one that claims these boolean entitlements."""
    data = bytearray(macho)
    lc = _signature_command(data)
    code_limit = struct.unpack_from("<I", data, lc + 8)[0]
    segments = {bytes(data[o + 8:o + 24]).rstrip(b"\0"): o for c, o in _load_commands(data) if c == LC_SEGMENT_64}

    def blob(magic: int, body: bytes) -> bytes:
        return struct.pack(">II", magic, 8 + len(body)) + body

    requirements = struct.pack(">III", 0xFADE0C01, 12, 0)
    xml = blob(0xFADE7171, plistlib.dumps(dict.fromkeys(entitlements, True)))
    der = blob(0xFADE7172, _entitlements_der(entitlements))
    pages = -(-code_limit // PAGE)
    ident = identifier.encode() + b"\0"
    special = 7
    header = 88
    hash_off = header + len(ident) + 32 * special
    cd_len = hash_off + 32 * pages
    blobs = [(0, cd_len), (2, len(requirements)), (5, len(xml)), (7, len(der)), (0x10000, 8)]
    total = 12 + 8 * len(blobs) + sum(n for _, n in blobs)
    space = -(-total // 16) * 16
    struct.pack_into("<I", data, lc + 12, space)
    linkedit = segments[b"__LINKEDIT"]
    file_off = struct.unpack_from("<Q", data, linkedit + 40)[0]
    file_size = code_limit + space - file_off
    struct.pack_into("<Q", data, linkedit + 48, file_size)
    struct.pack_into("<Q", data, linkedit + 32, -(-file_size // 0x4000) * 0x4000)

    text_size = struct.unpack_from("<Q", data, segments[b"__TEXT"] + 48)[0]
    cd = struct.pack(">IIIIIIIIIBBBBIIIIQQQQ", 0xFADE0C02, cd_len, 0x20400, 0x2, hash_off, header, special, pages,
                     code_limit, 32, 2, 0, 12, 0, 0, 0, 0, 0, 0, text_size, 1)
    if len(cd) != header:
        raise AssertionError(f"CodeDirectory header is {len(cd)} bytes")
    slots = {2: requirements, 5: xml, 7: der}
    cd += ident + b"".join(hashlib.sha256(slots[i]).digest() if i in slots else bytes(32)
                           for i in range(special, 0, -1))
    code = bytes(data[:code_limit])
    cd += b"".join(hashlib.sha256(code[i:i + PAGE]).digest() for i in range(0, code_limit, PAGE))
    bodies = [cd, requirements, xml, der, struct.pack(">II", 0xFADE0B01, 8)]
    index, off = b"", 12 + 8 * len(blobs)
    for (slot, _), body in zip(blobs, bodies, strict=True):
        index += struct.pack(">II", slot, off)
        off += len(body)
    signature = struct.pack(">III", 0xFADE0CC0, total, len(blobs)) + index + b"".join(bodies)
    return code + signature.ljust(space, b"\0")
