#!/usr/bin/env python3
"""boards/rk3588-common/pack_rk3588.py and stage1/: layout rules, the copy plan, and stage 1 itself on QEMU
virt with synthetic payloads (no Apple input): a stand-in EL2 stub checks a copied data payload and prints
the result, and stage 1 must refuse an image loaded over the region it copies to."""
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
sys.path.insert(0, str(REPO_ROOT / "boards" / "rk3588-common"))
import pack_rk3588 as pack  # noqa: E402

QEMU = shutil.which("qemu-system-aarch64")
HAVE_CROSS = shutil.which("aarch64-linux-gnu-gcc") is not None
PATTERN = 0x5A5AA5A5
DATA_PA = pack.TC_PA
PROTECT = pack.protected_region(pack.rk.MEM_SIZE)

STUB_ASM = f"""
    .text
    .global _start
_start:
    ldr     x1, =0x09000000
    ldr     x2, ={DATA_PA:#x}
    ldr     w3, [x2, #4092]
    ldr     w4, ={PATTERN:#x}
    adr     x0, bad
    cmp     w3, w4
    b.ne    print
    adr     x0, good
print:
    ldrb    w5, [x0], #1
    cbz     w5, done
1:  ldr     w6, [x1, #0x18]
    tbnz    w6, #5, 1b
    str     w5, [x1]
    b       print
done:
    wfe
    b       done
good: .asciz "STUB: payload intact\\r\\n"
bad:  .asciz "STUB: payload corrupt\\r\\n"
"""


def build_stand_in_stub(work: Path) -> bytes:
    (work / "stub.S").write_text(STUB_ASM)
    subprocess.run(["aarch64-linux-gnu-gcc", "-nostdlib", "-Wl,-Ttext=" + hex(pack.EL2_PA), "-Wl,--build-id=none",
                    str(work / "stub.S"), "-o", str(work / "stub.elf")], check=True, capture_output=True)
    subprocess.run(["aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", str(work / "stub.elf"),
                    str(work / "stub.bin")],
                   check=True)
    return (work / "stub.bin").read_bytes()


def run_qemu(image: Path, load_pa: int, until: bytes, timeout_s: float = 20) -> str:
    proc = subprocess.Popen([QEMU, "-M", "virt,virtualization=on,gic-version=3", "-cpu", "cortex-a76", "-m", "8G",
                             "-nographic", "-monitor", "none", "-serial", "stdio",
                             "-device", f"loader,file={image},addr={load_pa:#x},cpu-num=0,force-raw=on"],
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = bytearray()
    deadline = time.monotonic() + timeout_s
    try:
        while b"\n" not in out.partition(until)[2] and time.monotonic() < deadline:  # through the end of that line
            chunk = proc.stdout.read1(4096)
            if not chunk:
                break
            out.extend(chunk)
    finally:
        proc.kill()
        proc.wait(timeout=10)
        proc.stdout.close()
    return out.decode("ascii", errors="replace").replace("\r", "")


@unittest.skipUnless(HAVE_CROSS, "aarch64-linux-gnu-gcc not installed")
class Packing(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.work = Path(cls.tmp.name)
        cls.stage1, cls.plan_offset, cls.bss_end = pack.build_stage1(pack.QEMU_VIRT, cls.work)
        cls.stub = build_stand_in_stub(cls.work)
        cls.data = bytes(4092) + struct.pack("<I", PATTERN)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def payloads(self):
        return [pack.Payload("stub", pack.EL2_PA, self.stub), pack.Payload("data", DATA_PA, self.data)]

    def packed(self):
        return pack.pack(self.stage1, self.plan_offset, self.bss_end, self.payloads(), pack.EL2_PA, PROTECT)

    def test_plan_and_header(self):
        image = self.packed()
        self.assertEqual(struct.unpack_from("<Q", image, 0x10)[0], len(image))
        magic, count, image_bytes, lo, hi, entry = pack.PLAN_HEADER.unpack_from(image, self.plan_offset)
        self.assertEqual((magic, count, image_bytes, (lo, hi), entry),
                         (pack.PLAN_MAGIC, 2, len(image), PROTECT, pack.EL2_PA))
        first = pack.COPY.unpack_from(image, self.plan_offset + pack.PLAN_HEADER.size)
        self.assertGreaterEqual(first[0], self.bss_end, "payloads must not overlap stage 1's stack")
        for i, payload in enumerate(self.payloads()):
            src, dst, length = pack.COPY.unpack_from(image, self.plan_offset + pack.PLAN_HEADER.size + i * pack.COPY.size)
            self.assertEqual(dst, payload.dst_pa)
            self.assertEqual(length % pack.LINE_BYTES, 0)
            self.assertEqual(image[src:src + len(payload.data)], payload.data)

    def test_layout_conflicts_rejected(self):
        cases = {
            "overlaps": [pack.Payload("a", DATA_PA, bytes(0x100)), pack.Payload("b", DATA_PA + 0x40, b"x")],
            "inside": [pack.Payload("low", 0x1000, b"x")],
            "line-aligned": [pack.Payload("odd", DATA_PA + 8, b"x")],
            "at most": [pack.Payload(str(i), DATA_PA + i * 64, b"x") for i in range(pack.MAX_COPIES + 1)],
        }
        for message, payloads in cases.items():
            with self.subTest(message), self.assertRaisesRegex(pack.PackError, message):
                pack.pack(self.stage1, self.plan_offset, self.bss_end, payloads, pack.EL2_PA, PROTECT)
        with self.assertRaisesRegex(pack.PackError, "entry"):
            pack.pack(self.stage1, self.plan_offset, self.bss_end, self.payloads(), 0x1000, PROTECT)

    def test_board_stage1_targets_uart2_without_relocations(self):
        stage1, _, _ = pack.build_stage1(pack.RK3588, self.work)
        disasm = subprocess.run(["aarch64-linux-gnu-objdump", "-d", str(self.work / "stage1-rk3588.elf")],
                                check=True, capture_output=True, text=True).stdout
        self.assertIn("#0xfeb5, lsl #16", disasm)
        self.assertNotRegex(disasm, r"\b(ldxr|stxr|ldaxr|stlxr|cas|ldadd|swp)\b")
        self.assertEqual(struct.unpack_from("<I", stage1, 0x38)[0], 0x644D5241)

    @unittest.skipUnless(QEMU, "qemu-system-aarch64 not installed")
    def test_stage1_copies_and_enters_the_stub(self):
        image = self.work / "packed.img"
        image.write_bytes(self.packed())
        log = run_qemu(image, 0x1_0000_0000, b"STUB: payload")
        self.assertIn("[RK3588-S1] Malum stage 1 at 0x0000000100000000", log)
        self.assertIn(f"-> 0x{DATA_PA:016x}", log)
        self.assertIn(f"[RK3588-S1] entering the EL2 stub at 0x{pack.EL2_PA:016x}", log)
        self.assertIn("STUB: payload intact", log, log)

    @unittest.skipUnless(QEMU, "qemu-system-aarch64 not installed")
    def test_stage1_refuses_an_overlapping_load_address(self):
        image = self.work / "packed.img"
        image.write_bytes(self.packed())
        log = run_qemu(image, DATA_PA + 0x20_0000, b"FAIL")
        self.assertIn("[RK3588-S1] FAIL load the image lower", log, log)
        self.assertNotIn("copy", log)


if __name__ == "__main__":
    unittest.main()
