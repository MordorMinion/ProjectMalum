#!/usr/bin/env python3
"""Build an SD card image that boots Malum (M3) and saves the kernel's console after the board resets.

For boards without a serial console attached. The image is packed with pack_rk3588.py --ramlog: the
kernel console and the EL2 stub copy everything they print into a 1 MiB ring in RAM, and the stub keeps
the RK3588 watchdog fed until a deadline. U-Boot runs boot.scr from the card in three passes, told apart
by the files already on the card:

  1. no m3 files: fill a canary region with a pattern, load the image, arm the watchdog (about 89 s
     without feeding), save U-Boot's environment as m3-started.txt and boot the image with booti;
  2. after the reset (watchdog, or the user turning the power off and on): save the ring as
     m3-ramlog.bin and the canary check, reset cause and ring index as m3-result.txt;
  3. m3-ramlog.bin present: do nothing.

Whether RAM keeps its contents through the reset is not known for this board: m3_canary in m3-result.txt
says whether the canary pattern survived. decode_ramlog() turns m3-ramlog.bin back into text.

With --serial the card is for a board with a serial console: boot.scr loads the image and boots it every
time, arms no watchdog and writes nothing to the card. Pack that image with --wdt-deadline 0 --heartbeat 0.
With --nvme it also sets up PCIe, Ethernet and NVMe first, for an image packed with --system-root that starts
macOS from the NVMe drive.
"""
from __future__ import annotations

import argparse
import dataclasses
import hashlib
import shutil
import struct
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
sys.path.insert(0, str(REPO_ROOT / "bringup" / "hello-el2"))
sys.path.insert(0, str(REPO_ROOT / "boards" / "rk3588-common"))
import pack_rk3588 as pack  # noqa: E402
import sdcard  # noqa: E402

CANARY_PA = 0x482C_0000          # between boot_args and the RAM log header: nothing writes it after U-Boot
CANARY_WORDS = 0x4000            # 64 KiB
CANARY_PATTERN = 0x5A5A_A5A5
RING_SAVE_BYTES = 0x1000 + pack.console_16550.RING_BYTES
IMAGE_NAME = "malum-rk3588.img"
CRU_GLB_RST_ST = 0xFD7C_0C04
PART_SIZE = 256 * 1024 * 1024
SCRATCH_BYTES = 0x1_0000  # canary reference (CANARY_WORDS) and env export


@dataclasses.dataclass(frozen=True)
class Profile:
    board: str
    image_at: int     # booti address: outside Malum's protected range
    scratch: int      # env export and canary reference buffer
    watchdog: bool    # arm the RK3588 watchdog and read the CRU reset status


PROFILES = {
    "rk3588": Profile("rk3588", 0x0200_0000, 0x3000_0000, True),  # scratch above a ramdisk image
    "qemu": Profile("qemu", 0x1_0000_0000, 0x1_2000_0000, False),
}


def boot_script(p: Profile) -> str:
    part, wdt = "${devtype} ${m3dev}", pack.WDT_NS_BASE
    arm = f"""\
mw.l {wdt + 0x4:#x} 0xff
mw.l {wdt + 0xc:#x} 0x76
mw.l {wdt:#x} 0x1
setexpr.l m3_wdt_count_a *{wdt + 0x8:#x}
sleep 1
setexpr.l m3_wdt_count_b *{wdt + 0x8:#x}
echo "M3: watchdog armed, counter ${{m3_wdt_count_a}} then ${{m3_wdt_count_b}}"
""" if p.watchdog else 'echo "M3: no watchdog on this profile"\n'
    reset_status = f"setexpr.l m3_glb_rst_st *{CRU_GLB_RST_ST:#x}\n" if p.watchdog else "setenv m3_glb_rst_st none\n"
    return f"""\
# Malum M3 with the RAM log, board profile {p.board}. Built by bringup/m3-ramlog/m3_card.py.
# Pass 1 boots Malum; after the reset pass 2 saves the RAM log. Delete the m3 files to run again.
setenv m3dev ${{devnum}}:${{distro_bootpart}}
if test -e {part} m3-ramlog.bin; then
    echo "M3: m3-ramlog.bin is on the card, so this run is complete. Delete the m3 files to run again."
    exit
fi
if test -e {part} m3-started.txt; then
    echo "M3: second pass: saving the RAM log of the previous boot"
    save {part} {pack.RAMLOG_HEADER_PA:#x} m3-ramlog.bin {RING_SAVE_BYTES:#x}
    save {part} {pack.MONITOR_PA:#x} m3-monitor.bin {pack.MONITOR_BYTES:#x}
    mw.l {p.scratch:#x} {CANARY_PATTERN:#x} {CANARY_WORDS:#x}
    if cmp.l {CANARY_PA:#x} {p.scratch:#x} {CANARY_WORDS:#x}; then
        setenv m3_canary intact
    else
        setenv m3_canary changed
    fi
    env exists reset_reason || setenv reset_reason unknown
    {reset_status.strip()}
    setexpr.l m3_ring_index *{pack.RAMLOG_TEXT_PA - 4:#x}
    env export -t {p.scratch:#x} reset_reason m3_glb_rst_st m3_canary m3_ring_index
    save {part} {p.scratch:#x} m3-result.txt ${{filesize}}
    echo "M3: saved m3-ramlog.bin, m3-monitor.bin and m3-result.txt, canary ${{m3_canary}}. Done, you can power the board off."
    exit
fi
echo "M3: first pass: canary, watchdog, then Malum"
mw.l {CANARY_PA:#x} {CANARY_PATTERN:#x} {CANARY_WORDS:#x}
load {part} {p.image_at:#x} {IMAGE_NAME}
{arm.rstrip()}
env export -t {p.scratch:#x}
save {part} {p.scratch:#x} m3-started.txt ${{filesize}}
booti {p.image_at:#x} - ${{fdtcontroladdr}}
echo "M3: booti returned"
"""


# Left configured for the kernel's drivers: PCIe links and BARs, NVMe, and the Ethernet controller's MAC address.
# U-Boot writes the address only when it uses the port: without dhcp, macOS would have the factory address here
# and U-Boot's own one after a network start, so two DHCP leases. eth1 is the Orange Pi 5 Plus's cabled port.
NVME_SETUP = "pci enum\nsetenv autoload no\nsetenv netretry no\nsetenv ethact eth1\ndhcp\nnvme scan\n"


def serial_boot_script(p: Profile, nvme: bool = False) -> str:
    part = "${devtype} ${devnum}:${distro_bootpart}"
    return f"""\
# Malum with a serial console, board profile {p.board}. Built by bringup/m3-ramlog/m3_card.py --serial.
echo "Malum: loading {IMAGE_NAME}"
{NVME_SETUP if nvme else ""}if load {part} {p.image_at:#x} {IMAGE_NAME}; then
    booti {p.image_at:#x} - ${{fdtcontroladdr}}
    echo "Malum: booti returned"
else
    echo "Malum: cannot load {IMAGE_NAME}"
fi
"""


SERIAL_README = """\
Malum (RK3588) for a board with a serial console: UART2, 1500000 baud, 8N1, no flow control.

Every boot runs boot.scr, which loads malum-rk3588.img and boots it.
There is no watchdog reset and nothing is written to the card. To get U-Boot's prompt instead, press a
key during its countdown.
"""

CARD_README = """\
Malum M3 (RK3588) with the RAM log: no serial console needed.

First boot: U-Boot runs boot.scr, which boots Malum. The kernel's console is copied into RAM, and the
board resets itself when the kernel stops (about 90 s after it goes quiet, at most about 4 minutes).
Second boot (automatic after the reset): boot.scr saves
  m3-ramlog.bin  the console text captured in RAM
  m3-result.txt  whether RAM survived the reset (m3_canary), the reset cause, the ring index
m3-started.txt is U-Boot's environment from the first boot.
To run again, delete the m3 files.
"""


def decode_monitor(data: bytes) -> str:
    """Text of m3-monitor.bin (the monitor core's log, NUL-terminated); empty if the monitor never ran."""
    text = data.split(b"\0", 1)[0]
    if text and not text.startswith(pack.MONITOR_MAGIC):
        raise ValueError("m3-monitor.bin does not start with the monitor magic")
    return text.decode(errors="replace")


def decode_ramlog(data: bytes) -> str:
    """Text of an m3-ramlog.bin (header page plus ring), oldest byte first."""
    if not data.startswith(pack.RAMLOG_MAGIC):
        raise ValueError("not a RAM log: magic missing (RAM did not survive, or the kernel never started)")
    ring = data[0x1000:0x1000 + pack.console_16550.RING_BYTES]
    index = struct.unpack_from("<I", data, 0xFFC)[0]
    end = len(ring.rstrip(b"\x00"))
    if end < len(ring):  # stage 1 zeroed the ring, so trailing zeros mean it never wrapped
        ring = ring[:end]
    else:  # wrapped: the oldest byte is at the write index
        pos = index & (len(ring) - 1)
        ring = ring[pos:] + ring[:pos]
    return ring.replace(b"\x00", b"").decode("utf-8", errors="replace").replace("\r", "")


def check_placement(p: Profile, image_len: int) -> None:
    """The loaded image must not cover U-Boot's scratch buffer (pass 1 writes it before booti) and, on the
    board, must end below Malum's protected range."""
    end = p.image_at + image_len
    if p.image_at <= p.scratch < end or p.image_at < p.scratch + SCRATCH_BYTES <= end:
        raise ValueError(f"image at {p.image_at:#x}..{end:#x} overlaps the scratch buffer at {p.scratch:#x}")
    if p.watchdog and end > pack.rk.MALUM_LOW:
        raise ValueError(f"image ends at {end:#x}, inside Malum's protected range from {pack.rk.MALUM_LOW:#x}")


def partition_size(image_len: int) -> int:
    """PART_SIZE, or the image plus 64 MiB rounded up to 64 MiB when that is larger (ramdisk images)."""
    step = 64 * 1024 * 1024
    return max(PART_SIZE, (image_len + 2 * step - 1) // step * step)


def build_card(p: Profile, image: bytes, uboot: bytes | None, work: Path, serial: bool = False,
               nvme: bool = False) -> bytes:
    check_placement(p, len(image))
    script, readme = (serial_boot_script(p, nvme), SERIAL_README) if serial or nvme else (boot_script(p), CARD_README)
    files = {"boot.scr": sdcard.script_image(script), IMAGE_NAME: image, "README.txt": readme.encode()}
    return sdcard.assemble_card(sdcard.build_partition(files, work, partition_size(len(image))), uboot)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--board", choices=sorted(PROFILES), default="rk3588")
    ap.add_argument("--image", type=Path, required=True, help="malum image packed with pack_rk3588.py --ramlog")
    ap.add_argument("--u-boot", type=Path, help="u-boot-rockchip.bin for sector 64 (rk3588)")
    ap.add_argument("--out", type=Path, help="default build/rk3588/m3-sdcard-<board>.img")
    ap.add_argument("--serial", action="store_true",
                    help="boot every time, without the watchdog and the passes that save the RAM log")
    ap.add_argument("--nvme", action="store_true",
                    help="as --serial, for macOS on an NVMe drive (an image packed with --system-root)")
    args = ap.parse_args()
    for tool in ("mkfs.vfat", "mcopy"):
        if not shutil.which(tool):
            raise SystemExit(f"{tool} not found (packages: dosfstools, mtools)")
    image = args.image.read_bytes()
    if not (args.serial or args.nvme) and pack.RAMLOG_MAGIC not in image:
        raise SystemExit(f"{args.image} has no RAM log payload: pack it with --ramlog")
    out = args.out or Path(f"build/rk3588/m3-sdcard-{args.board}.img")
    with tempfile.TemporaryDirectory() as tmp:
        card = build_card(PROFILES[args.board], image, args.u_boot.read_bytes() if args.u_boot else None, Path(tmp),
                          args.serial, args.nvme)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(card)
    print(f"[m3-card] {out}: {len(card) // 2**20} MiB, sha256 {hashlib.sha256(card).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
