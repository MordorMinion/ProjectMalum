"""The USB 2 controllers' driver (malum-usb2) on QEMU's EHCI and OHCI, with disks, a keyboard, a mouse and hubs.

It needs an arm64 Linux kernel, whose path is in MALUM_LINUX_IMAGE (any distribution's: it only has to map the registers)."""

import array
import os
import shutil
import socket
import subprocess
import tempfile
import time
import unittest
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCES = ["tests/qemu_usb2.c", "hcd.c", "ehci.c", "ohci.c", "port.c"]
KERNEL = os.environ.get("MALUM_LINUX_IMAGE", "")
CC = shutil.which("aarch64-linux-gnu-gcc")
QEMU = shutil.which("qemu-system-aarch64")


def initrd(program: bytes) -> bytes:
    """A cpio archive (newc) with that one file as /init"""
    out = b""
    for name, mode, data in ((b"init", 0o100755, program), (b"TRAILER!!!", 0, b"")):
        head = b"070701" + b"".join(b"%08X" % v for v in (1, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(name) + 1, 0))
        entry = head + name + b"\0"
        entry += bytes(-len(entry) % 4) + data
        out += entry + bytes(-len(entry) % 4)
    return out


@unittest.skipUnless(CC and QEMU and Path(KERNEL).is_file(), "needs qemu-system-aarch64, a cross compiler and MALUM_LINUX_IMAGE")
class Usb2OnQemu(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        program = Path(cls.dir.name) / "init"
        subprocess.run([CC, "-std=gnu11", "-static", "-O2", "-Wall", "-Wextra", "-Werror", "-o", program,
                        *(ROOT / "malum-usb2" / s for s in SOURCES)], check=True)
        (Path(cls.dir.name) / "initrd").write_bytes(initrd(program.read_bytes()))

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def run_with(self, *devices, act="", limit=100, more=()):
        """The guest's output. `act`: what QEMU's monitor is told when the guest waits for the user."""
        with tempfile.TemporaryDirectory() as tmp:
            disk = Path(tmp) / "disk"
            disk.write_bytes(bytes(8 << 20))
            monitor = Path(tmp) / "monitor"
            args = [QEMU, "-M", "virt,gic-version=3", "-cpu", "cortex-a76", "-smp", "2", "-m", "1024", "-display", "none",
                    "-serial", "stdio", "-monitor", f"unix:{monitor},server,nowait", "-no-reboot",
                    "-kernel", KERNEL, "-initrd", f"{self.dir.name}/initrd",
                    "-append", "console=ttyAMA0 mem=768M rdinit=/init iomem=relaxed quiet",
                    "-device", "ich9-usb-ehci1,id=fast", "-device", "pci-ohci,masterbus=fast.0,firstport=0,num-ports=3",
                    "-drive", f"if=none,id=disk,format=raw,file={disk}", *more]
            for device in devices:
                args += ["-device", device]
            with subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as qemu:
                text, end = b"", time.monotonic() + limit
                os.set_blocking(qemu.stdout.fileno(), False)
                last = 0.0
                while qemu.poll() is None and time.monotonic() < end and b"Kernel panic" not in text:
                    text += qemu.stdout.read() or b""
                    if b"READY" in text and act and time.monotonic() - last > 0.5:
                        last = time.monotonic()
                        with socket.socket(socket.AF_UNIX) as s:
                            s.connect(str(monitor))
                            s.sendall(f"{act}\n".encode())
                            time.sleep(0.05)
                    time.sleep(0.05)
                qemu.kill()
                text += qemu.stdout.read() or b""
        text = text.decode(errors="replace").replace("\r", "")
        self.assertIn("RESULT all good", text, text)
        return text

    def test_disk(self):
        self.assertIn("at EHCI", self.run_with("usb-storage,bus=fast.0,port=1,drive=disk"))

    def test_disk_behind_a_hub(self):
        text = self.run_with("usb-hub,bus=fast.0,port=1", "usb-storage,bus=fast.0,port=1.2,drive=disk")
        self.assertIn("at OHCI", text)  # QEMU's hub has 12 Mbit/s

    def test_keyboard(self):
        self.assertIn("at", self.run_with("usb-kbd,bus=fast.0,port=1", act="sendkey a"))

    def test_slow_keyboard(self):
        self.assertIn("at OHCI", self.run_with("usb-kbd,bus=fast.0,port=1,usb_version=1", act="sendkey a"))

    def test_mouse_behind_a_hub(self):
        self.run_with("usb-hub,bus=fast.0,port=1", "usb-mouse,bus=fast.0,port=1.3", act="mouse_move 20 10")

    def test_sound(self):
        with tempfile.TemporaryDirectory() as tmp:
            text = self.run_with("usb-audio,bus=fast.0,port=1,audiodev=ear",
                                 more=("-audiodev", f"wav,id=ear,path={tmp}/wav,out.frequency=48000"))
            with wave.open(f"{tmp}/wav") as heard:
                self.assertEqual((heard.getframerate(), heard.getnchannels(), heard.getsampwidth()), (48000, 2, 2))
                samples = array.array("h", heard.readframes(heard.getnframes()))
        self.assertIn("at OHCI", text)
        # The two sides count in opposite directions. QEMU's clock is not the guest's: it drops or repeats some now and then.
        steps = [(b - a) & 0xffff for a, b in zip(samples[::2], samples[2::2])]
        right = sum(step == 1 for step in steps)
        opposite = sum(abs(a + b + 1) <= 1 for a, b in zip(samples[::2], samples[1::2]) if a or b)
        self.assertGreater(right, 4 * 48000 * 0.8)
        self.assertGreater(opposite, right * 0.99)


if __name__ == "__main__":
    unittest.main()
