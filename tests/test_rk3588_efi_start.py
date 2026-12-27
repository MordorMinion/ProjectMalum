"""boards/rk3588-common/u-boot/efi_start.c under QEMU with Debian's UEFI (package qemu-efi-aarch64): it starts an arm64 image from
the EFI partition of an NVMe drive at EL2 with MMU and caches off, and says what is wrong when it cannot.
"""
from __future__ import annotations

import shutil
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

UBOOT = Path(__file__).resolve().parents[1] / "boards/rk3588-common/u-boot"
UEFI = Path("/usr/share/qemu-efi-aarch64/QEMU_EFI.fd")
TOOLS = ("clang", "lld-link", "aarch64-linux-gnu-gcc", "mkfs.vfat", "mcopy", "mmd", "sgdisk", "qemu-system-aarch64")
MIB = 1 << 20

# Says on QEMU's PL011 where it is and what of the MMU and the caches is on, then switches the machine off.
IMAGE = r"""
_start: b entry
    .long 0
    .quad 0, _end - _start, 0x8, 0, 0, 0
    .ascii "ARM\x64"
    .long 0
entry: ldr x1, =0x09000000
    adr x2, text
1:  ldrb w3, [x2], #1
    cbz w3, 2f
    str w3, [x1]
    b 1b
2:  mrs x4, currentel
    lsr x4, x4, #2
    add w4, w4, #'0'
    str w4, [x1]
    mrs x4, sctlr_el2
    mov x5, #0x1005
    tst x4, x5
    mov w4, #'0'
    cinc w4, w4, ne
    str w4, [x1]
    mov w4, #'.'
    str w4, [x1]
    ldr x0, =0x84000008
    smc #0
3:  b 3b
text: .asciz "\nIMAGE "
    .ltorg
    .balign 16
_end:
"""


@unittest.skipUnless(all(map(shutil.which, TOOLS)) and UEFI.is_file(), "needs qemu-efi-aarch64 and " + ", ".join(TOOLS))
class EfiStart(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.dir.cleanup)
        cls.work = Path(cls.dir.name)
        cls.run_tool(UBOOT / "efi_start.sh", cls.work)
        (cls.work / "image.S").write_text(IMAGE)
        cls.run_tool("aarch64-linux-gnu-gcc", "-c", cls.work / "image.S", "-o", cls.work / "image.o")
        cls.run_tool("aarch64-linux-gnu-ld", "-Ttext=0", "-e", "0", cls.work / "image.o", "-o", cls.work / "image.elf")
        cls.run_tool("aarch64-linux-gnu-objcopy", "-O", "binary", cls.work / "image.elf", cls.work / "image")

    @staticmethod
    def run_tool(*command):
        subprocess.run([str(c) for c in command], check=True, capture_output=True)

    def start(self, image: Path | None, until: str, el2: bool = True) -> str:
        """What the console says until `until` comes, or for a minute"""
        work = Path(tempfile.mkdtemp(dir=self.work))
        fat, disk, console = work / "fat", work / "disk", work / "console"
        fat.write_bytes(bytes(64 * MIB))
        self.run_tool("mkfs.vfat", "-F", "32", fat)
        self.run_tool("mmd", "-i", fat, "::/EFI", "::/EFI/BOOT")
        self.run_tool("mcopy", "-i", fat, self.work / "BOOTAA64.EFI", "::/EFI/BOOT/")
        if image:
            self.run_tool("mcopy", "-i", fat, image, "::/malum-uboot2.img")
        disk.write_bytes(bytes(MIB) + fat.read_bytes() + bytes(MIB))
        self.run_tool("sgdisk", "-n", "1:2048:+64M", "-t", "1:ef00", disk)
        console.touch()
        machine = subprocess.Popen(
            ["qemu-system-aarch64", "-M", f"virt,virtualization={'on' if el2 else 'off'}", "-cpu", "cortex-a76", "-m", "1G",
             "-bios", str(UEFI), "-display", "none", "-monitor", "none", "-net", "none", "-serial", f"file:{console}",
             "-drive", f"file={disk},if=none,id=d,format=raw", "-device", "nvme,serial=x,drive=d"])
        try:
            end = time.monotonic() + 60
            while time.monotonic() < end and until not in (text := console.read_text(errors="replace")):
                time.sleep(0.2)
        finally:
            machine.kill()
            machine.wait()
        return text

    def test_starts_the_image(self):
        self.assertIn("IMAGE 20.", self.start(self.work / "image", "IMAGE 20."))

    def test_says_what_is_wrong(self):
        junk = self.work / "junk"
        junk.write_bytes(bytes(range(256)) * 16)
        for image, el2, message in ((None, True, "no malum-uboot2.img"), (junk, True, "is not an arm64 image"),
                                    (self.work / "image", False, "does not run at EL2")):
            with self.subTest(message=message):
                self.assertIn(message, self.start(image, message, el2))


if __name__ == "__main__":
    unittest.main()
