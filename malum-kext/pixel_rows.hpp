#pragma once
/* Rows of pixels for the display, 8 or 16 at a time. The vector registers matter less for the arithmetic than for the
 * stores: a frame buffer outside dram-size is device memory for XNU, where every store is a bus transfer of its own.
 * For the same reason `out` must be aligned to 16 bytes; anything else faults there.
 *
 * The kernel is built with -mgeneral-regs-only because its code must not use vector registers unawares. Using them here
 * is safe: XNU saves them at every exception, from EL1 too, and switches d8-d15 with the thread; these are v0-v7 and
 * v16-v18, which a function may change anyway.
 *
 * Both return how many pixels they did: `count` rounded down to whole blocks. */

#include <stdint.h>

/* 'RGhA' (half floats, R in bits 0-15, G 16-31, B 32-47) to opaque BGRA8888. The result is that of iomfb_rk3588.cpp's table
 * for gamma-encoded values, except for 4 of the 65536 halves (0x1805-0x1807, 0x1e07), which come out one step darker. */
static inline uint32_t half_to_bgra_x8(uint32_t *out, const uint64_t *in, uint32_t count) {
    static const uint8_t kOrder[16] = {2, 1, 0, 255, 6, 5, 4, 255, 10, 9, 8, 255, 14, 13, 12, 255};
    const uint32_t blocks = count / 8u;
    uint64_t left = blocks;
    if (left == 0u) return 0u;
    __asm__ volatile(".arch_extension fp16\n"
                     ".arch_extension simd\n"
                     "ldr q16, [%[order]]\n"
                     "movi v17.4s, #0xff, lsl #24\n"
                     "movi v18.8h, #0xff\n"
                     "1: ldp q0, q1, [%[in]], #32\n"
                     "ldp q2, q3, [%[in]], #32\n"
                     /* 65536 * x, below 0 and NaN: 0, from 1 on: 65535 */
                     "fcvtzu v0.8h, v0.8h, #16\n"
                     "fcvtzu v1.8h, v1.8h, #16\n"
                     "fcvtzu v2.8h, v2.8h, #16\n"
                     "fcvtzu v3.8h, v3.8h, #16\n"
                     /* u - u / 256, rounded up, is 255 / 256 of it */
                     "uqadd v4.8h, v0.8h, v18.8h\n"
                     "uqadd v5.8h, v1.8h, v18.8h\n"
                     "uqadd v6.8h, v2.8h, v18.8h\n"
                     "uqadd v7.8h, v3.8h, v18.8h\n"
                     "ushr v4.8h, v4.8h, #8\n"
                     "ushr v5.8h, v5.8h, #8\n"
                     "ushr v6.8h, v6.8h, #8\n"
                     "ushr v7.8h, v7.8h, #8\n"
                     "sub v0.8h, v0.8h, v4.8h\n"
                     "sub v1.8h, v1.8h, v5.8h\n"
                     "sub v2.8h, v2.8h, v6.8h\n"
                     "sub v3.8h, v3.8h, v7.8h\n"
                     "uqrshrn v0.8b, v0.8h, #8\n"
                     "uqrshrn v2.8b, v2.8h, #8\n"
                     "uqrshrn2 v0.16b, v1.8h, #8\n"
                     "uqrshrn2 v2.16b, v3.8h, #8\n"
                     "tbl v0.16b, {v0.16b}, v16.16b\n"
                     "tbl v2.16b, {v2.16b}, v16.16b\n"
                     "orr v0.16b, v0.16b, v17.16b\n"
                     "orr v2.16b, v2.16b, v17.16b\n"
                     "subs %[left], %[left], #1\n"
                     "stp q0, q2, [%[out]], #32\n"
                     "b.ne 1b\n"
                     : [out] "+r"(out), [in] "+r"(in), [left] "+r"(left)
                     : [order] "r"(kOrder)
                     : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v16", "v17", "v18", "cc", "memory");
    return blocks * 8u;
}

/* BGRA8888 with alpha made opaque */
static inline uint32_t opaque_bgra_x16(uint32_t *out, const uint32_t *in, uint32_t count) {
    const uint32_t blocks = count / 16u;
    uint64_t left = blocks;
    if (left == 0u) return 0u;
    __asm__ volatile(".arch_extension simd\n"
                     "movi v17.4s, #0xff, lsl #24\n"
                     "1: ldp q0, q1, [%[in]], #32\n"
                     "ldp q2, q3, [%[in]], #32\n"
                     "orr v0.16b, v0.16b, v17.16b\n"
                     "orr v1.16b, v1.16b, v17.16b\n"
                     "orr v2.16b, v2.16b, v17.16b\n"
                     "orr v3.16b, v3.16b, v17.16b\n"
                     "subs %[left], %[left], #1\n"
                     "stp q0, q1, [%[out]], #32\n"
                     "stp q2, q3, [%[out]], #32\n"
                     "b.ne 1b\n"
                     : [out] "+r"(out), [in] "+r"(in), [left] "+r"(left)
                     :
                     : "v0", "v1", "v2", "v3", "v17", "cc", "memory");
    return blocks * 16u;
}
