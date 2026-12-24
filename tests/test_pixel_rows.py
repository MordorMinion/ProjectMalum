"""malum-kext/pixel_rows.hpp against the display driver's table, for every half float (needs qemu-aarch64)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GCC, QEMU = "aarch64-linux-gnu-gcc", shutil.which("qemu-aarch64") or shutil.which("qemu-aarch64-static")

PROGRAM = r"""
#include "pixel_rows.hpp"
static void fill(uint32_t *p, unsigned n) {
    while (n) p[--n] = 0x55555555u;
}
/* iomfb_rk3588.cpp's build_half_lut for gamma-encoded values */
static uint32_t table(uint32_t h) {
    const uint32_t e = h >> 10 & 31u, m = h & 0x3ffu;
    if (h & 0x8000u) return 0u;
    if (e == 31u) return m ? 0u : 255u;
    const uint64_t f = e ? (uint64_t)(1024u + m) << (e - 1u) : m;
    return f >= 1ull << 24 ? 255u : (uint32_t)((f * 255u + (1u << 23)) >> 24);
}
static uint64_t in[65536 + 9];
static uint32_t out[65536 + 9] __attribute__((aligned(16))), copy[64] __attribute__((aligned(16)));
static int test(void) {
    int wrong = 0;
    for (uint32_t h = 0; h < 65536u; ++h)
        in[h] = h | (uint64_t)(uint16_t)(h * 7u + 1u) << 16 | (uint64_t)(uint16_t)(h * 31u + 5u) << 32 | 0x1234ull << 48;
    fill(out, sizeof out / 4);
    if (half_to_bgra_x8(out, in, 65536u + 7u) != 65536u || out[65536] != 0x55555555u) return 1;
    for (uint32_t h = 0; h < 65536u; ++h)
        for (int c = 0; c < 3; ++c) {
            const uint32_t half = in[h] >> 16 * c & 0xffffu, want = table(half), got = out[h] >> (16 - 8 * c) & 255u;
            const int known = (half >= 0x1805u && half <= 0x1807u) || half == 0x1e07u;
            if (out[h] >> 24 != 255u || got + (uint32_t)known != want) ++wrong;
        }
    fill(copy, 64);
    if (opaque_bgra_x16(copy, (const uint32_t *)in + 1, 47u) != 32u || copy[32] != 0x55555555u) return 2;
    for (int i = 0; i < 32; ++i)
        if (copy[i] != (((const uint32_t *)in)[i + 1] | 0xff000000u)) return 3;
    if (half_to_bgra_x8(out, in, 7u) != 0u || opaque_bgra_x16(copy, copy, 15u) != 0u) return 4;
    return wrong != 0 ? 5 : 0;
}
void _start(void) { /* no libc for the target needed: exit(test()) */
    register long status __asm__("x0") = test();
    register long number __asm__("x8") = 93;
    __asm__ volatile("svc #0" ::"r"(status), "r"(number));
    __builtin_unreachable();
}
"""


@unittest.skipUnless(shutil.which(GCC) and QEMU, "needs aarch64-linux-gnu-gcc and qemu-aarch64")
class PixelRows(unittest.TestCase):
    def test_every_half_and_block_ends(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp, "rows.c"), Path(tmp, "rows")
            source.write_text(PROGRAM)
            subprocess.run([GCC, "-O2", "-static", "-nostdlib", "-ffreestanding", "-Wall", "-Werror", "-x", "c",
                            f"-I{ROOT / 'malum-kext'}", str(source),
                            "-o", str(binary)], check=True)
            self.assertEqual(subprocess.run([QEMU, "-cpu", "max", str(binary)], timeout=60).returncode, 0)


if __name__ == "__main__":
    unittest.main()
