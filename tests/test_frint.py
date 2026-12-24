#!/usr/bin/env python3
"""malum-xlate/frint.h against the instructions themselves, which qemu-aarch64's "max" processor has."""
from __future__ import annotations

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GCC, QEMU = "aarch64-linux-gnu-gcc", shutil.which("qemu-aarch64") or shutil.which("qemu-aarch64-static")

PROGRAM = r"""
#include "frint.h"
static long call(long number, long a, long b, long c) {
    register long x8 __asm__("x8") = number, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}
static void print(uint64_t v, char end) {
    char text[17];
    for (int i = 0; i < 16; ++i) text[i] = "0123456789abcdef"[v >> (60 - 4 * i) & 15];
    text[16] = end;
    call(64, 1, (long)text, 17);
}
static void differs(unsigned what, uint64_t in, uint64_t want, uint64_t got) {
    print(what, ' '), print(in, ' '), print(want, ' '), print(got, '\n');
}
static uint64_t seed = 88172645463325252ull;
static uint64_t next(void) {
    seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;
    return seed;
}
static uint64_t real_double(unsigned op, uint64_t v) {
    register uint64_t d0 __asm__("d0") = v;
    switch (op) {
    case 0: __asm__(".arch armv8.5-a\n frint32z %d0, %d0" : "+w"(d0)); break;
    case 1: __asm__(".arch armv8.5-a\n frint32x %d0, %d0" : "+w"(d0)); break;
    case 2: __asm__(".arch armv8.5-a\n frint64z %d0, %d0" : "+w"(d0)); break;
    default: __asm__(".arch armv8.5-a\n frint64x %d0, %d0" : "+w"(d0)); break;
    }
    return d0;
}
static uint32_t real_single(unsigned op, uint32_t v) {
    register uint32_t s0 __asm__("s0") = v;
    switch (op) {
    case 0: __asm__(".arch armv8.5-a\n frint32z %s0, %s0" : "+w"(s0)); break;
    case 1: __asm__(".arch armv8.5-a\n frint32x %s0, %s0" : "+w"(s0)); break;
    case 2: __asm__(".arch armv8.5-a\n frint64z %s0, %s0" : "+w"(s0)); break;
    default: __asm__(".arch armv8.5-a\n frint64x %s0, %s0" : "+w"(s0)); break;
    }
    return s0;
}
static unsigned long wrong, count;
static void check(uint64_t d, uint32_t s) {
    for (uint64_t mode = 0; mode < 4; ++mode) {
        __asm__ volatile("msr fpcr, %0\n isb" ::"r"(mode << 22));
        for (unsigned op = 0; op < 4; ++op) {
            const unsigned width = op < 2 ? 32 : 64, m = op & 1 ? (unsigned)mode : FRINT_ZERO;
            const uint64_t a = real_double(op, d), b = frint_double(d, width, m);
            const uint32_t e = real_single(op, s), f = frint_single(s, width, m);
            if (a != b && wrong++ < 5) differs(op << 4 | m, d, a, b);
            if (e != f && wrong++ < 5) differs(1u << 8 | op << 4 | m, s, e, f);
            count += 2;
        }
    }
}
void _start(void) {
    static const double edge[] = {0, 0.25, 0.5, 0.75, 1, 1.5, 2.5, 3.5, 2147483646.5, 2147483647, 2147483647.5,
                                  2147483648., 2147483648.5, 2147483649., 4294967296., 9223372036854774784.,
                                  9223372036854775808., 9223372036854777856., 4503599627370495.5, 4503599627370496.,
                                  1e300, 1e-300, 5e-324};
    for (unsigned i = 0; i < sizeof edge / sizeof *edge; ++i)
        for (int sign = 0; sign < 2; ++sign) {
            union { double f; uint64_t u; } d = {.f = sign ? -edge[i] : edge[i]};
            union { float f; uint32_t u; } s = {.f = (float)d.f};
            for (int near = -2; near <= 2; ++near) check(d.u + (uint64_t)near, s.u + (uint32_t)near);
        }
    check(0x7ff0000000000000ull, 0x7f800000u), check(0xfff0000000000000ull, 0xff800000u);
    check(0x7ff8000000000000ull, 0x7fc00000u), check(0x7ff0000000000001ull, 0x7f800001u);
    for (unsigned i = 0; i < 200000; ++i) {
        const uint64_t v = next(), e = 1023 - 3 + next() % 70; /* mostly around the interesting sizes */
        check(i & 1 ? v : (v & ~(0x7ffull << 52)) | e << 52,
              i & 1 ? (uint32_t)v : ((uint32_t)v & ~(0xffu << 23)) | (uint32_t)(127 - 3 + next() % 70) << 23);
    }
    print(count, '\n');
    call(93, wrong != 0, 0, 0);
}
"""


@unittest.skipUnless(shutil.which(GCC) and QEMU, f"needs {GCC} and qemu-aarch64")
class Frint(unittest.TestCase):
    def test_against_the_instructions(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp) / "t.c", Path(tmp) / "t"
            source.write_text(PROGRAM)
            subprocess.run([GCC, "-O2", "-static", "-nostdlib", "-ffreestanding", "-Wall", f"-I{ROOT / 'malum-xlate'}", str(source), "-o", str(binary)],
                           check=True)
            run = subprocess.run([QEMU, "-cpu", "max", str(binary)], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout)
        self.assertGreater(int(run.stdout.split()[-1], 16), 6_000_000)


if __name__ == "__main__":
    unittest.main()
