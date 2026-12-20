#!/usr/bin/env python3
"""bringup/hello-el2/sdcard.py: the M1 card that saves hello-el2's report without a serial console.

Boots the qemu profile card under QEMU's own U-Boot (Debian package u-boot-qemu) at EL2 with four cores:
the boot script must save m1-env.txt, m1.dtb and an m1.log equal to the serial output, and a second boot
must leave the card alone."""
from __future__ import annotations

import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "bringup" / "hello-el2"))
import sdcard  # noqa: E402

QEMU = shutil.which("qemu-system-aarch64")
QEMU_UBOOT = Path("/usr/lib/u-boot/qemu_arm64/u-boot.bin")
HAVE_TOOLS = all(shutil.which(t) for t in ("aarch64-linux-gnu-gcc", "mkfs.vfat", "mcopy", "mdir"))
PART = f"@@{sdcard.PART_START}"


def card_files(card: Path) -> list[str]:
    out = subprocess.run(["mdir", "-b", "-i", f"{card}{PART}", "::"], check=True, capture_output=True,
                         text=True).stdout
    return sorted(line.removeprefix("::/") for line in out.split())


def card_read(card: Path, name: str) -> bytes:
    return subprocess.run(["mcopy", "-n", "-i", f"{card}{PART}", f"::{name}", "-"], check=True,
                          capture_output=True).stdout


def boot(card: Path, timeout_s: int = 40) -> str:
    proc = subprocess.run(["timeout", str(timeout_s), QEMU, "-M", "virt,virtualization=on,gic-version=3",
                           "-cpu", "cortex-a76", "-smp", "4", "-m", "1G", "-nographic", "-monitor", "none",
                           "-serial", "stdio", "-bios", str(QEMU_UBOOT),
                           "-drive", f"if=none,file={card},format=raw,id=d0",
                           "-device", "virtio-blk-device,drive=d0"],
                          stdin=subprocess.DEVNULL, capture_output=True)
    return proc.stdout.decode("ascii", errors="replace").replace("\r", "")


@unittest.skipUnless(HAVE_TOOLS, "needs aarch64-linux-gnu-gcc, dosfstools and mtools")
class Card(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.work = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_uimage_header(self):
        img = sdcard.uimage(b"\x01" * 100, sdcard.IH_TYPE_KERNEL, 0x200000, "x")
        magic, hcrc = struct.unpack_from(">II", img)
        self.assertEqual(magic, sdcard.UIMAGE_MAGIC)
        self.assertEqual(hcrc, zlib.crc32(img[:4] + b"\0\0\0\0" + img[8:64]))
        self.assertEqual(struct.unpack_from(">I", img, 24)[0], zlib.crc32(img[64:]))
        if shutil.which("mkimage"):
            (self.work / "x.uimg").write_bytes(img)
            out = subprocess.run(["mkimage", "-l", str(self.work / "x.uimg")], capture_output=True, text=True)
            self.assertIn("AArch64 Linux Kernel Image", out.stdout, out.stdout + out.stderr)

    def test_layout(self):
        card = sdcard.build_card(sdcard.PROFILES["rk3588"], b"\xaa" * 4096, self.work)
        self.assertEqual(card[sdcard.UBOOT_OFFSET:sdcard.UBOOT_OFFSET + 4096], b"\xaa" * 4096)
        self.assertEqual(card[510:512], b"\x55\xaa")
        boot_flag, ptype, start, count = struct.unpack_from("<B3xB3xII", card, 446)
        self.assertEqual((boot_flag, ptype, start * 512, count * 512),
                         (0x80, 0x0C, sdcard.PART_START, sdcard.PART_SIZE))
        with self.assertRaisesRegex(sdcard.CardError, "runs into the partition"):
            sdcard.build_card(sdcard.PROFILES["rk3588"], bytes(sdcard.PART_START), self.work)

    def test_script_reads_the_report_where_hello_writes_it(self):
        p = sdcard.PROFILES["rk3588"]
        sdcard.hello_build.build("rk3588", self.work)
        report = sdcard.report_offset(self.work / "hello-el2-rk3588.elf")
        self.assertEqual(report, 0x10000)
        script = sdcard.boot_script(p, report)
        self.assertIn(f"env import -t {p.load + report:#x}", script)
        self.assertIn(f"save ${{devtype}} ${{m1dev}} {p.load + report + 0x100:#x} m1.log ${{m1len}}", script)
        self.assertNotRegex(script, r"\bsetexpr\b|\bdcache\b|'")  # absent from the board's U-Boot config

    @unittest.skipUnless(QEMU and QEMU_UBOOT.is_file(), "needs qemu-system-aarch64 and u-boot-qemu")
    def test_qemu_u_boot_saves_the_report_once(self):
        card_path = self.work / "card.img"
        (self.work / "build").mkdir()
        card_path.write_bytes(sdcard.build_card(sdcard.PROFILES["qemu"], None, self.work / "build"))
        console = boot(card_path)
        self.assertIn("## Application terminated, rc = 0x0", console, console[-3000:])
        self.assertEqual(card_files(card_path), sorted(["boot.scr", "hello-el2.uimg", "README.txt",
                                                        "m1-env.txt", "m1.dtb", "m1.log"]))
        log = card_read(card_path, "m1.log").decode()
        self.assertIn("entered_by=go", log)
        self.assertIn("M1 SUMMARY board=qemu-virt cores=4 pass=4 fail=0", log)
        start = console.index("\nM1 hello-el2 board=")
        self.assertEqual(log, console[start:console.index("M1 DONE. Returning to U-Boot.\n") + 30])
        self.assertEqual(card_read(card_path, "m1.dtb")[:4], b"\xd0\x0d\xfe\xed")
        self.assertIn(b"fdtcontroladdr=", card_read(card_path, "m1-env.txt"))

        second = boot(card_path, 25)
        self.assertIn("hello-el2 already ran", second)
        self.assertNotIn("Starting application", second)
        self.assertEqual(card_read(card_path, "m1.log").decode(), log)


if __name__ == "__main__":
    unittest.main()
