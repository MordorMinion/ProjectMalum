#!/usr/bin/env python3
"""bringup/hello-el2 (RK3588 M1): build both board profiles, check the Image header, and boot the QEMU
profile on QEMU virt (cortex-a76, EL2, GICv3) at the -kernel address and at a moved address."""
from __future__ import annotations

import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "bringup" / "hello-el2"))
import build as hello_build  # noqa: E402

QEMU = shutil.which("qemu-system-aarch64")
QEMU_BASE = ["-M", "virt,virtualization=on,gic-version=3", "-cpu", "cortex-a76", "-smp", "4", "-m", "1G",
             "-nographic", "-monitor", "none", "-serial", "stdio"]
BOOT_TIMEOUT_S = 30


def run_until_summary(args: list[str]) -> str:
    """Run QEMU until the M1 SUMMARY line is printed or the timeout passes; return the serial output."""
    proc = subprocess.Popen([QEMU, *QEMU_BASE, *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    out = bytearray()
    deadline = time.monotonic() + BOOT_TIMEOUT_S
    try:
        while time.monotonic() < deadline and b"M1 SUMMARY" not in out:
            chunk = proc.stdout.read1(4096)
            if not chunk:
                break
            out.extend(chunk)
        while b"M1 SUMMARY" in out and not out.rstrip(b"\r").endswith(b"\n") and time.monotonic() < deadline:
            out.extend(proc.stdout.read1(4096))
    finally:
        proc.kill()
        proc.wait(timeout=10)
        proc.stdout.close()
    return out.decode("ascii", errors="replace").replace("\r", "")


@unittest.skipUnless(shutil.which("aarch64-linux-gnu-gcc"), "aarch64-linux-gnu-gcc not installed")
class HelloEl2Test(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        out = Path(cls.tmp.name)
        cls.images = {board: hello_build.build(board, out) for board in ("rk3588", "qemu")}

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_image_header(self):
        for board, img in self.images.items():
            with self.subTest(board=board):
                data = img.read_bytes()
                (code0,) = struct.unpack_from("<I", data, 0)
                self.assertEqual(code0 >> 26, 0b000101, "code0 must be a B instruction")
                info = hello_build.check_image(img)
                self.assertEqual(info["text_offset"], 0)
                self.assertEqual(info["flags"], 0x8)
                self.assertGreater(info["image_size"], info["file_size"], "image_size must cover .bss stacks")

    def test_check_image_rejects_bad_header(self):
        bad = bytearray(self.images["qemu"].read_bytes())
        struct.pack_into("<I", bad, 0x38, 0)
        path = Path(self.tmp.name) / "bad.img"
        path.write_bytes(bytes(bad))
        with self.assertRaises(SystemExit):
            hello_build.check_image(path)
        struct.pack_into("<I", bad, 0x38, hello_build.IMAGE_MAGIC)
        struct.pack_into("<Q", bad, 0x10, 16)
        path.write_bytes(bytes(bad))
        with self.assertRaises(SystemExit):
            hello_build.check_image(path)

    def test_board_profiles_are_distinct(self):
        rk3588, qemu = self.images["rk3588"].read_bytes(), self.images["qemu"].read_bytes()
        self.assertIn(b"board=rk3588", rk3588)
        self.assertNotIn(b"qemu-virt", rk3588)
        self.assertIn(b"board=qemu-virt", qemu)
        # The RK3588 profile polls the 16550 LSR at UART2 + 0x14; the QEMU one the PL011 FR at + 0x18.
        disasm = subprocess.run(["aarch64-linux-gnu-objdump", "-d", str(self.images["rk3588"].with_suffix(".elf"))],
                                check=True, capture_output=True, text=True).stdout
        self.assertIn("#0xfeb5, lsl #16", disasm)

    def _assert_all_pass(self, log: str, expect_fdt: bool):
        self.assertIn("M1 SUMMARY board=qemu-virt cores=4 pass=4 fail=0", log, log)
        self.assertEqual(log.count("verdict=PASS"), 4, log)
        self.assertNotIn("FAIL", log, log)
        self.assertIn("M1 psci version=1.1", log)
        for slot in range(4):
            self.assertIn(f"M1 cpu{slot} decoded: pa_bits=", log)
            self.assertRegex(log, rf"M1 cpu{slot} mpidr=0x[0-9a-f]+ Cortex-A76 r\d+p\d+ CurrentEL=2")
        if expect_fdt:
            self.assertIn("M1 memory bank 0: base=0x0000000040000000 size=0x0000000040000000", log)
            self.assertIn("M1 memory banks=1 total_mib=1024", log)
            self.assertIn("M1 memreserve entries=", log)
        else:
            self.assertIn("M1 fdt=0x0000000000000000 (none or misaligned, skipped)", log)

    @unittest.skipUnless(QEMU, "qemu-system-aarch64 not installed")
    def test_qemu_boot_as_linux_image(self):
        self._assert_all_pass(run_until_summary(["-kernel", str(self.images["qemu"])]), expect_fdt=True)

    @unittest.skipUnless(QEMU and shutil.which("dtc"), "qemu-system-aarch64 or dtc not installed")
    def test_qemu_reports_reserved_memory(self):
        tmp = Path(self.tmp.name)
        subprocess.run([QEMU, *QEMU_BASE, "-machine", f"dumpdtb={tmp / 'virt.dtb'}"], check=True,
                       capture_output=True)
        dts = subprocess.run(["dtc", "-q", "-I", "dtb", "-O", "dts", str(tmp / "virt.dtb")], check=True,
                             capture_output=True, text=True).stdout
        dts = dts.replace("/dts-v1/;", "/dts-v1/;\n/memreserve/ 0x7f000000 0x1000;\n/memreserve/ 0x7f100000 0x20000;", 1)
        rsv = """
	reserved-memory {
		#address-cells = <0x02>;
		#size-cells = <0x02>;
		ranges;
		tfa@40010000 { reg = <0x00 0x40010000 0x00 0x10000>; no-map; };
		optee@7e000000 { reg = <0x00 0x7e000000 0x00 0x200000>, <0x00 0x7e400000 0x00 0x1000>; no-map; };
		linux,cma { compatible = "shared-dma-pool"; reusable; size = <0x00 0x1000000>; };
	};
"""
        root_end = dts.rstrip().rindex("};")
        (tmp / "virt-rsv.dts").write_text(dts[:root_end] + rsv + dts[root_end:])
        subprocess.run(["dtc", "-q", "-I", "dts", "-O", "dtb", "-o", str(tmp / "virt-rsv.dtb"),
                        str(tmp / "virt-rsv.dts")], check=True)
        log = run_until_summary(["-kernel", str(self.images["qemu"]), "-dtb", str(tmp / "virt-rsv.dtb")])
        self._assert_all_pass(log, expect_fdt=True)
        for line in (
            "M1 memreserve 0: base=0x000000007f000000 size=0x0000000000001000 end=0x000000007f001000",
            "M1 memreserve 1: base=0x000000007f100000 size=0x0000000000020000 end=0x000000007f120000",
            "M1 memreserve entries=2",
            "M1 reserved tfa@40010000: base=0x0000000040010000 size=0x0000000000010000 end=0x0000000040020000 no-map",
            "M1 reserved optee@7e000000: base=0x000000007e000000 size=0x0000000000200000 end=0x000000007e200000 no-map",
            "M1 reserved optee@7e000000: base=0x000000007e400000 size=0x0000000000001000 end=0x000000007e401000 no-map",
            "M1 reserved linux,cma: dynamic size=0x0000000001000000",
            "reserved_regions=3",
        ):
            self.assertIn(line, log)

    @unittest.skipUnless(QEMU, "qemu-system-aarch64 not installed")
    def test_qemu_boot_at_moved_address(self):
        # booti may place the image at any 2 MiB-aligned base; this one differs from QEMU's -kernel base.
        loader = f"loader,file={self.images['qemu']},addr=0x47e00000,cpu-num=0"
        log = run_until_summary(["-device", loader])
        self._assert_all_pass(log, expect_fdt=False)
        self.assertIn("image=0x0000000047e0", log)


if __name__ == "__main__":
    unittest.main()
