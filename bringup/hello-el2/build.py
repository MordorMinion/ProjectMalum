#!/usr/bin/env python3
"""Build hello-el2 (M1) as a Linux arm64 Image for U-Boot booti (rk3588) or QEMU virt -kernel (qemu).

The image is position-independent: booti may move it to any 2 MiB-aligned address. The build fails if
the linked ELF carries a dynamic relocation, if the Image header is malformed, or if image_size does not
cover the loaded bytes.
"""
from __future__ import annotations

import argparse
import hashlib
import struct
import subprocess
import sys
from pathlib import Path

SRC = Path(__file__).resolve().parent
BOARDS = {"rk3588": "-DBOARD_RK3588", "qemu": "-DBOARD_QEMU"}
CFLAGS = [
    "-ffreestanding", "-nostdlib", "-Os", "-std=c11", "-Wall", "-Wextra", "-Werror",
    "-march=armv8.2-a", "-mgeneral-regs-only", "-mstrict-align", "-fno-jump-tables",
    "-fpie", "-fno-plt", "-fno-stack-protector", "-fno-asynchronous-unwind-tables",
]
IMAGE_MAGIC = 0x644D5241  # "ARM\x64"


def check_image(path: Path) -> dict:
    data = path.read_bytes()
    if len(data) < 64:
        raise SystemExit(f"{path}: shorter than the 64-byte Image header")
    text_offset, image_size, flags = struct.unpack_from("<QQQ", data, 8)
    (magic,) = struct.unpack_from("<I", data, 0x38)
    if magic != IMAGE_MAGIC:
        raise SystemExit(f"{path}: bad Image magic {magic:#x}")
    if image_size < len(data) or image_size % 16:
        raise SystemExit(f"{path}: image_size {image_size} does not cover the {len(data)} loaded bytes")
    return {"text_offset": text_offset, "image_size": image_size, "flags": flags, "file_size": len(data)}


def symbol_value(elf: Path, name: str) -> int:
    out = subprocess.run(["aarch64-linux-gnu-nm", str(elf)], check=True, capture_output=True, text=True).stdout
    for line in out.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[2] == name:
            return int(fields[0], 16)
    raise SystemExit(f"{elf}: symbol {name} not found")


def build(board: str, out_dir: Path) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    elf = out_dir / f"hello-el2-{board}.elf"
    img = out_dir / f"hello-el2-{board}.img"
    subprocess.run(["aarch64-linux-gnu-gcc", *CFLAGS, BOARDS[board], "-I", str(SRC),
                    "-static-pie", "-Wl,--no-dynamic-linker", "-Wl,-z,text", "-Wl,--build-id=none",
                    "-Wl,-z,noexecstack", "-Wl,--no-warn-rwx-segments", "-Wl,-T," + str(SRC / "hello.ld"),
                    str(SRC / "start.S"), str(SRC / "hello.c"), "-o", str(elf)], check=True)
    relocs = subprocess.run(["aarch64-linux-gnu-readelf", "-rW", str(elf)], check=True,
                            capture_output=True, text=True).stdout
    if "R_AARCH64" in relocs:
        raise SystemExit(f"{elf}: dynamic relocations present; the image would break when booti moves it:\n{relocs}")
    subprocess.run(["aarch64-linux-gnu-objcopy", "-O", "binary", "--remove-section=.dynamic",
                    "--remove-section=.rela.dyn", "--remove-section=.got", "--remove-section=.got.plt",
                    str(elf), str(img)], check=True)
    # image_size cannot be a link-time constant in the header without a dynamic relocation, so it is
    # written here: the image runs from offset 0 up to __bss_end (stacks included).
    image_size = symbol_value(elf, "__bss_end")
    data = bytearray(img.read_bytes())
    struct.pack_into("<Q", data, 0x10, image_size)
    img.write_bytes(bytes(data))
    info = check_image(img)
    digest = hashlib.sha256(img.read_bytes()).hexdigest()
    print(f"[hello-el2] {img} board={board} file={info['file_size']} B image_size={info['image_size']} B "
          f"sha256={digest}")
    return img


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--board", choices=sorted(BOARDS), action="append",
                    help="board profile (repeatable; default: all)")
    ap.add_argument("--out-dir", type=Path, default=Path("build/bringup/hello-el2"))
    args = ap.parse_args()
    for board in args.board or sorted(BOARDS):
        build(board, args.out_dir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
