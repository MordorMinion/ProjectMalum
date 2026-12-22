#!/usr/bin/env python3
"""bringup/m3-ramlog/m3_card.py and the RAM log in pack_rk3588.py: where the ring lives, the stub options,
the three-pass boot script and decoding m3-ramlog.bin.

With MALUM_SLOW_TESTS=1 and the M0 inputs present, also runs the whole flow on QEMU (about 2 minutes):
QEMU's own U-Boot boots the qemu profile card, Malum runs for 60 s, the QEMU monitor resets the machine,
and the second pass must save a ring equal to the console output and find the canary intact."""
from __future__ import annotations

import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "bringup" / "m3-ramlog"))
sys.path.insert(0, str(REPO_ROOT / "bringup" / "qemu-gicv3"))
import m3_card  # noqa: E402

pack = m3_card.pack
rk = pack.rk
RING = pack.console_16550.RING_BYTES
QEMU_UBOOT = Path("/usr/lib/u-boot/qemu_arm64/u-boot.bin")
SLOW = os.environ.get("MALUM_SLOW_TESTS") == "1"


def ramlog(ring: bytes, index: int) -> bytes:
    header = bytearray(0x1000)
    header[:len(pack.RAMLOG_MAGIC)] = pack.RAMLOG_MAGIC
    struct.pack_into("<I", header, 0xFFC, index)
    return bytes(header) + ring.ljust(RING, b"\x00")


class Layout(unittest.TestCase):
    def test_ring_sits_in_the_loaded_region(self):
        payload = pack.ramlog_payload()
        self.assertEqual(payload.dst_pa, pack.RAMLOG_HEADER_PA)
        self.assertEqual(len(payload.data), 0x1000 + RING)
        self.assertTrue(payload.data.startswith(pack.RAMLOG_MAGIC))
        self.assertEqual(payload.data[0xFFC:], bytes(4 + RING))  # index and ring start zeroed
        self.assertGreaterEqual(pack.RAMLOG_HEADER_PA, pack.BA_PA + 0x1000)
        self.assertLessEqual(pack.RAMLOG_TEXT_PA + RING, pack.RD_PA)
        ba = rk.build_boot_args(0x1000, rk.MEM_SIZE, 0)
        top_kd = struct.unpack_from("<Q", ba, 32)[0]
        self.assertGreaterEqual(top_kd, pack.RAMLOG_TEXT_PA + RING, "ring must stay below topOfKernelData")
        self.assertFalse(pack.RAMLOG_HEADER_PA <= m3_card.CANARY_PA < pack.RAMLOG_TEXT_PA + RING)
        self.assertGreaterEqual(m3_card.CANARY_PA, pack.BA_PA + 0x1000)

    def test_monitor_log_sits_between_canary_and_ring(self):
        payload = pack.monitor_payload()
        self.assertEqual((payload.dst_pa, payload.data), (pack.MONITOR_PA, bytes(pack.MONITOR_BYTES)))
        self.assertGreaterEqual(pack.MONITOR_PA, m3_card.CANARY_PA + 4 * m3_card.CANARY_WORDS)
        self.assertLessEqual(pack.MONITOR_PA + pack.MONITOR_BYTES, pack.RAMLOG_HEADER_PA)

    def test_kernel_va_is_linear(self):
        self.assertEqual(pack.kernel_va(pack.KC_PA), 0xFFFFFE0007004000)
        self.assertEqual(pack.kernel_va(pack.RAMLOG_TEXT_PA), 0xFFFFFE000C300000)

    def test_watchdog_only_on_the_board(self):
        with tempfile.TemporaryDirectory() as td, self.assertRaisesRegex(pack.PackError, "board only"):
            pack.build_el2_stub(pack.QEMU_VIRT, Path(td), ramlog=True, wdt_deadline_s=60)

    @unittest.skipUnless(shutil.which("aarch64-linux-gnu-gcc"), "needs aarch64-linux-gnu-gcc")
    def test_board_stub_feeds_the_watchdog(self):
        with tempfile.TemporaryDirectory() as td:
            pack.build_el2_stub(pack.RK3588, Path(td), ramlog=True, wdt_deadline_s=150, heartbeat_s=10,
                                monitor=True)
            disasm = subprocess.run(["aarch64-linux-gnu-objdump", "-d", str(Path(td) / "el2-rk3588.elf")],
                                    check=True, capture_output=True, text=True).stdout
        for pattern in (r"#0xfeaf, lsl #16|#0xfeaf0000",       # WDT_NS
                        r"#0x76\b",                             # WDT_CRR restart value
                        r"#0x482ffffc|#0x48300000|#0x4830, lsl #16",  # ring index and text PA
                        r"dc\tcivac",
                        r"#0xfe69, lsl #16|#0xfe690000",       # GICR frame 0, SGI_base (heartbeat)
                        r"cntv_ctl_el0",
                        r"#0x482e, lsl #16|#0x482e0000",       # monitor log
                        r"#0xfd10, lsl #16",                    # CPU0 CoreSight debug / PMU blocks
                        r"#0xc200, lsl #0|#0xfd10c200|#0xc200\b",  # PMPCSR
                        r"#0xc4000003|#0xc400, lsl #16"):       # PSCI CPU_ON
            self.assertTrue(re.search(pattern, disasm), f"{pattern} not in the stub disassembly")
        for pattern in (r"\s[qv][0-9]+[,.]", r"\bfmov\b"):     # MMU off at EL2: no FP/SIMD
            self.assertFalse(re.search(pattern, disasm), f"{pattern} in the stub disassembly")


    @unittest.skipUnless(shutil.which("aarch64-linux-gnu-gcc"), "needs aarch64-linux-gnu-gcc")
    def test_qemu_stub_builds_with_monitor(self):
        with tempfile.TemporaryDirectory() as td:  # QEMU has no CoreSight: the PC sampling is left out
            pack.build_el2_stub(pack.QEMU_VIRT, Path(td), ramlog=True, heartbeat_s=10, monitor=True)
            pack.build_el2_stub(pack.QEMU_VIRT, Path(td), ramlog=True, monitor=True)


class Script(unittest.TestCase):
    def test_board_passes(self):
        s = m3_card.boot_script(m3_card.PROFILES["rk3588"])
        first = s[s.index('echo "M3: first pass'):]
        order = [first.index(x) for x in ("mw.l 0x482c0000", "load ", "mw.l 0xfeaf0000 0x1",
                                          "m3-started.txt", "booti 0x2000000")]
        self.assertEqual(order, sorted(order))
        self.assertIn("mw.l 0xfeaf0004 0xff", s)        # TOP 15: 2^31 cycles of 24 MHz, about 89 s
        self.assertIn(f"save ${{devtype}} ${{m3dev}} {pack.RAMLOG_HEADER_PA:#x} m3-ramlog.bin 0x101000", s)
        self.assertIn("save ${devtype} ${m3dev} 0x482e0000 m3-monitor.bin 0x1f000", s)
        self.assertIn("*0xfd7c0c04", s)                 # CRU_GLB_RST_ST
        self.assertLess(s.index("m3-ramlog.bin; then"), s.index("m3-started.txt; then"))
        self.assertNotIn("'", s)

    def test_serial_card_only_loads_and_boots(self):
        for profile in m3_card.PROFILES.values():
            s = m3_card.serial_boot_script(profile)
            self.assertLess(s.index(f"load ${{devtype}} ${{devnum}}:${{distro_bootpart}} {profile.image_at:#x} "),
                            s.index(f"booti {profile.image_at:#x} - ${{fdtcontroladdr}}"))
            for word in ("mw", "save", "m3-started", "0xfeaf"):  # no watchdog, nothing written to the card
                self.assertNotIn(word, s)

    def test_nvme_card_sets_up_the_devices_first(self):
        profile = m3_card.PROFILES["rk3588"]
        s = m3_card.serial_boot_script(profile, nvme=True)
        order = [s.index(w) for w in ("pci enum\n", "setenv ethact eth1\n", "dhcp\n", "nvme scan\n", "load $", "booti ")]
        self.assertEqual(order, sorted(order))
        self.assertNotIn("pci enum", m3_card.serial_boot_script(profile))

    @unittest.skipUnless(shutil.which("aarch64-linux-gnu-gcc"), "needs aarch64-linux-gnu-gcc")
    def test_serial_card_stub_leaves_the_watchdog_alone(self):
        with tempfile.TemporaryDirectory() as td:
            pack.build_el2_stub(pack.a76(pack.RK3588), Path(td), ramlog=True, wdt_deadline_s=0, heartbeat_s=0,
                                monitor=True)
            elf = Path(td) / "el2-rk3588.elf"
            disasm = subprocess.run(["aarch64-linux-gnu-objdump", "-d", str(elf)], check=True, capture_output=True,
                                    text=True).stdout
            self.assertNotIn(b"[EL2 HB]", elf.read_bytes())
        self.assertFalse(re.search(r"#0xfeaf, lsl #16|#0xfeaf0000", disasm), "the stub touches WDT_NS")

    def test_ramdisk_image_fits(self):
        rd_image = 440 * 2**20  # stage 1 + payloads + the 356 MiB ramdisk
        for profile in m3_card.PROFILES.values():
            m3_card.check_placement(profile, rd_image)
        self.assertGreaterEqual(m3_card.partition_size(rd_image), rd_image + 32 * 2**20)
        self.assertEqual(m3_card.partition_size(80 * 2**20), m3_card.PART_SIZE)
        with self.assertRaisesRegex(ValueError, "scratch"):
            m3_card.check_placement(m3_card.Profile("x", 0x0200_0000, 0x0A00_0000, False), rd_image)
        with self.assertRaisesRegex(ValueError, "protected"):
            m3_card.check_placement(m3_card.Profile("x", 0x0200_0000, 0x0100_0000, True), 0x3f00_0000)

    def test_qemu_profile_touches_no_rk3588_registers(self):
        s = m3_card.boot_script(m3_card.PROFILES["qemu"])
        self.assertNotIn("0xfeaf", s)
        self.assertNotIn("0xfd7c", s)
        self.assertIn("booti 0x100000000", s)


class Decode(unittest.TestCase):
    def test_unwrapped(self):
        self.assertEqual(m3_card.decode_ramlog(ramlog(b"\x00boot\r\nok\r\n", 11)), "boot\nok\n")

    def test_wrapped(self):
        ring = bytearray(b"a" * RING)
        ring[:4] = b"NEW\n"
        ring[4:8] = b"OLD:"
        text = m3_card.decode_ramlog(ramlog(bytes(ring), 4))
        self.assertTrue(text.startswith("OLD:a") and text.endswith("aNEW\n"))

    def test_monitor(self):
        log = pack.MONITOR_MAGIC + b"t_s=0x0 sync=0x1\n"
        self.assertEqual(m3_card.decode_monitor(log + bytes(64)), log.decode())
        self.assertEqual(m3_card.decode_monitor(bytes(pack.MONITOR_BYTES)), "")
        with self.assertRaisesRegex(ValueError, "magic"):
            m3_card.decode_monitor(b"junk\0")

    def test_no_magic(self):
        with self.assertRaisesRegex(ValueError, "magic"):
            m3_card.decode_ramlog(bytes(0x1000 + RING))


@unittest.skipUnless(SLOW, "set MALUM_SLOW_TESTS=1 for the 2-minute QEMU run")
class QemuReset(unittest.TestCase):
    def build_card(self, work: Path, serial: bool = False) -> Path:
        """A qemu profile card without a ramdisk."""
        import rk3588_profile_qemu as q
        harness = q.harness
        for path in (harness.DT_IN, harness.KC_IMG, harness.RD_TC, QEMU_UBOOT):
            if not path.is_file():
                self.skipTest(f"missing {path}")
        tc = harness.build_trustcache()
        dt = q.build_device_tree(len(tc), 0)
        ba = rk.build_boot_args(len(dt), rk.MEM_SIZE, 0)
        stage1, plan, bss = pack.build_stage1(pack.QEMU_VIRT, work)
        kernel = pack.console_16550.patch_image_ring(harness.KC_IMG.read_bytes(),
                                                     pack.kernel_va(pack.RAMLOG_TEXT_PA), uart="pl011")
        payloads = pack.standard_payloads(pack.build_el2_stub(pack.QEMU_VIRT, work, ramlog=True), tc, kernel,
                                          dt, ba, None) + [pack.ramlog_payload()]
        image = pack.pack(stage1, plan, bss, payloads, pack.EL2_PA, pack.protected_region(rk.MEM_SIZE))
        card = work / "card.img"
        card.write_bytes(m3_card.build_card(m3_card.PROFILES["qemu"], image, None, work, serial))
        return card

    def test_serial_card_boots_every_time(self):
        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            console = self.run_with_reset(self.build_card(work, serial=True), work / "mon.sock", run_s=15,
                                          until=b"Darwin Kernel Version", times=2)
        self.assertEqual(console.count("Malum: loading malum-rk3588.img"), 2)
        self.assertNotIn("Malum: booti returned", console)

    def test_second_pass_saves_the_console(self):
        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            card = self.build_card(work)
            console = self.run_with_reset(card, work / "mon.sock", run_s=60)
            part = f"{card}@@{m3_card.sdcard.PART_START}"
            result = subprocess.run(["mcopy", "-n", "-i", part, "::m3-result.txt", "-"], check=True,
                                    capture_output=True).stdout
            saved = subprocess.run(["mcopy", "-n", "-i", part, "::m3-ramlog.bin", "-"], check=True,
                                   capture_output=True).stdout
        self.assertIn(b"m3_canary=intact", result)
        text = m3_card.decode_ramlog(saved)
        run = console[console.index("============================================================\n[PI5-M27-EL2]") - 1:]
        run = run[:run.index("\nU-Boot ")] if "\nU-Boot " in run else run
        self.assertIn("Darwin Kernel Version", text)
        self.assertEqual(text.rstrip(), run.rstrip())

    def run_with_reset(self, card: Path, monitor: Path, run_s: int, until: bytes = b"M3: saved", times: int = 1) -> str:
        cmd = ["qemu-system-aarch64", "-M", "virt,virtualization=on,gic-version=3", "-cpu", "cortex-a76",
               "-smp", "113", "-m", "8G", "-nographic", "-serial", "stdio", "-monitor", f"unix:{monitor},server,nowait",
               "-bios", str(QEMU_UBOOT), "-drive", f"if=none,file={card},format=raw,id=d0",
               "-device", "virtio-blk-device,drive=d0"]
        proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        os.set_blocking(proc.stdout.fileno(), False)
        out, entered, reset = bytearray(), None, False
        deadline = time.monotonic() + 400
        try:
            while time.monotonic() < deadline and out.count(until) < times:
                chunk = proc.stdout.read(65536)
                if chunk:
                    out.extend(chunk)
                if entered is None and b"[PI5-M27-EL2] Entering" in out:
                    entered = time.monotonic()
                if entered and not reset and time.monotonic() - entered > run_s:
                    with socket.socket(socket.AF_UNIX) as sock:
                        sock.connect(str(monitor))
                        sock.sendall(b"system_reset\n")
                    reset = True
                time.sleep(0.2)
            time.sleep(1)
        finally:
            proc.kill()
            proc.wait(timeout=10)
            proc.stdout.close()
        self.assertTrue(reset, "Malum never started")
        return out.decode("utf-8", errors="replace").replace("\r", "")


if __name__ == "__main__":
    unittest.main()
