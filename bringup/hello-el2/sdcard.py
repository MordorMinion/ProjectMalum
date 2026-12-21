#!/usr/bin/env python3
"""Build an SD card image that runs hello-el2 (M1) once and saves its report on the card.

No serial console is needed. U-Boot finds boot.scr on the FAT partition. The script loads hello-el2 as a
legacy uImage and runs `bootm start`, `loados` and `prep`, which apply the same device tree fixups as
booti (memory banks, reservations) but return to the prompt. It then starts hello-el2 with `go` and saves
these files to the same partition:

  m1-env.txt  U-Boot's environment, written before hello-el2 starts. It also marks the run as started:
              while it exists the script does nothing, so a crash and reset cannot loop.
  m1.dtb      the fixed-up device tree that hello-el2 parses
  m1.log      the report: the same text as on the serial console

m1-env.txt without m1.log means hello-el2 hung or crashed: the serial console is needed to see where.

The script uses only commands in mainline U-Boot's default configuration for the board (no setexpr and
no dcache). hello-el2 returns the report length as "m1len=<hex>" text that the script reads with
`env import`. With --u-boot, the card also carries U-Boot itself (u-boot-rockchip.bin at sector 64).
"""
from __future__ import annotations

import argparse
import dataclasses
import hashlib
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

SRC = Path(__file__).resolve().parent
sys.path.insert(0, str(SRC))
import build as hello_build  # noqa: E402

SECTOR = 512
UBOOT_OFFSET = 64 * SECTOR          # Rockchip boot ROM reads idbloader at sector 64
PART_START = 16 * 1024 * 1024       # past u-boot-rockchip.bin (about 10 MiB)
PART_SIZE = 64 * 1024 * 1024
UIMAGE_MAGIC = 0x27051956
IH_OS_LINUX, IH_ARCH_ARM64, IH_TYPE_KERNEL, IH_TYPE_SCRIPT, IH_COMP_NONE = 5, 22, 2, 6, 0
UIMG_NAME = "hello-el2.uimg"


@dataclasses.dataclass(frozen=True)
class Profile:
    board: str
    load: int       # where bootm places hello-el2 (2 MiB aligned, so booti_setup does not move it)
    uimg_at: int    # where the script loads the uImage file
    scratch: int    # env export buffer


PROFILES = {
    "rk3588": Profile("rk3588", 0x0200_0000, 0x0C00_0000, 0x0A00_0000),
    "qemu": Profile("qemu", 0x4040_0000, 0x4400_0000, 0x4600_0000),
}


class CardError(Exception):
    pass


def uimage(payload: bytes, image_type: int, load: int, name: str) -> bytes:
    """Legacy U-Boot image (include/image.h struct legacy_img_hdr), as mkimage writes it."""
    fields = [IH_OS_LINUX, IH_ARCH_ARM64, image_type, IH_COMP_NONE]
    def header(hcrc: int) -> bytes:
        return struct.pack(">IIIIIII4B32s", UIMAGE_MAGIC, hcrc, 0, len(payload), load, load,
                           zlib.crc32(payload), *fields, name.encode()[:31])
    return header(zlib.crc32(header(0))) + payload


def script_image(text: str) -> bytes:
    """boot.scr: a legacy script image (one part: length, zero terminator, then the text)."""
    body = text.encode()
    return uimage(struct.pack(">II", len(body), 0) + body, IH_TYPE_SCRIPT, 0, "hello-el2 M1")


def boot_script(p: Profile, report: int) -> str:
    text, part = p.load + report + 0x100, "${devtype} ${m1dev}"
    return f"""\
# hello-el2, Malum RK3588 M1, board profile {p.board}: runs once and saves its report on this partition.
# Built by bringup/hello-el2/sdcard.py. To run it again, delete m1-env.txt, m1.dtb and m1.log.
setenv m1dev ${{devnum}}:${{distro_bootpart}}
if test -e {part} m1-env.txt; then
    echo "M1: m1-env.txt is on the card, so hello-el2 already ran. Delete the m1 files to run it again."
    exit
fi
echo "M1: saving the U-Boot environment to m1-env.txt"
env export -t {p.scratch:#x}
save {part} {p.scratch:#x} m1-env.txt ${{filesize}}
load {part} {p.uimg_at:#x} {UIMG_NAME}
bootm start {p.uimg_at:#x} - ${{fdtcontroladdr}}
bootm loados
bootm prep
fdt addr ${{fdtaddr}}
fdt header get m1dtbsize totalsize
save {part} ${{fdtaddr}} m1.dtb ${{m1dtbsize}}
echo "M1: running hello-el2 at {p.load:#x}; device tree at ${{fdtaddr}}"
go {p.load:#x} ${{fdtaddr}}
env import -t {p.load + report:#x}
save {part} {text:#x} m1.log ${{m1len}}
echo "M1: report saved as m1.log, ${{m1len}} bytes. Done, you can power the board off."
"""


CARD_README = """\
hello-el2 (Malum RK3588 milestone M1)

U-Boot runs boot.scr from this partition, which starts hello-el2 once and saves:
  m1-env.txt  U-Boot's environment (written first; while it exists the script does not run again)
  m1.dtb      the device tree hello-el2 reads
  m1.log      hello-el2's report

m1-env.txt without m1.log: hello-el2 hung or crashed; use the serial console to see where.
To run again, delete those three files.
"""


def report_offset(elf: Path) -> int:
    return hello_build.symbol_value(elf, "m1_report")


def build_partition(files: dict[str, bytes], work: Path, size: int = PART_SIZE) -> bytes:
    fat = work / "fat.img"
    with fat.open("wb") as f:
        f.truncate(size)
    subprocess.run(["mkfs.vfat", "-F", "32", "-n", "M1", str(fat)], check=True, capture_output=True)
    for name, data in files.items():
        (work / name).write_bytes(data)
        subprocess.run(["mcopy", "-i", str(fat), str(work / name), f"::{name}"], check=True)
    return fat.read_bytes()


def build_card(p: Profile, uboot: bytes | None, work: Path) -> bytes:
    hello_img = hello_build.build(p.board, work)
    report = report_offset(work / f"hello-el2-{p.board}.elf")
    image_size = hello_build.check_image(hello_img)["image_size"]
    if p.load % 0x200000:
        raise CardError(f"load address {p.load:#x} is not 2 MiB aligned: booti_setup would move the image")
    if p.load < p.uimg_at < p.load + image_size or p.uimg_at < p.load < p.uimg_at + 0x100000:
        raise CardError("the uImage buffer overlaps the load address")
    files = {
        "boot.scr": script_image(boot_script(p, report)),
        UIMG_NAME: uimage(hello_img.read_bytes(), IH_TYPE_KERNEL, p.load, "hello-el2 " + p.board),
        "README.txt": CARD_README.encode(),
    }
    return assemble_card(build_partition(files, work), uboot)


def assemble_card(part: bytes, uboot: bytes | None) -> bytes:
    """MBR with one bootable FAT32 (LBA) partition at PART_START, and U-Boot at sector 64 if given."""
    if uboot is not None and UBOOT_OFFSET + len(uboot) > PART_START:
        raise CardError(f"U-Boot ({len(uboot)} bytes) runs into the partition at {PART_START:#x}")
    card = bytearray(PART_START + len(part))
    entry = struct.pack("<B3sB3sII", 0x80, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff",
                        PART_START // SECTOR, len(part) // SECTOR)
    card[446:462] = entry
    card[510:512] = b"\x55\xaa"
    if uboot is not None:
        card[UBOOT_OFFSET:UBOOT_OFFSET + len(uboot)] = uboot
    card[PART_START:] = part
    return bytes(card)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--board", choices=sorted(PROFILES), default="rk3588")
    ap.add_argument("--u-boot", type=Path, help="u-boot-rockchip.bin to place at sector 64 (rk3588 only)")
    ap.add_argument("--out", type=Path, help="default build/bringup/hello-el2/m1-sdcard-<board>.img")
    args = ap.parse_args()
    if args.u_boot and args.board != "rk3588":
        ap.error("--u-boot applies to the rk3588 profile only")
    for tool in ("mkfs.vfat", "mcopy", "aarch64-linux-gnu-gcc"):
        if not shutil.which(tool):
            raise SystemExit(f"{tool} not found (packages: dosfstools, mtools, gcc-aarch64-linux-gnu)")
    out = args.out or Path(f"build/bringup/hello-el2/m1-sdcard-{args.board}.img")
    with tempfile.TemporaryDirectory() as tmp:
        try:
            card = build_card(PROFILES[args.board], args.u_boot.read_bytes() if args.u_boot else None,
                              Path(tmp))
        except CardError as e:
            raise SystemExit(f"[m1-sdcard] {e}") from None
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(card)
    print(f"[m1-sdcard] {out}: {len(card) // (1024 * 1024)} MiB, U-Boot {'included' if args.u_boot else 'not included'}, "
          f"sha256 {hashlib.sha256(card).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
