/* The instructions that malum_el1_shim.c emulates for applications, compared with the same in C. Build for macOS or Linux on
 * arm64, run on the board; on a processor that has the instructions it checks this program. Prints "0 wrong" at the end.
 *   cc -O1 -mcpu=apple-m1 emulation_check.c -o emulation_check */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "frint.h"

typedef struct {
    uint64_t d[2];
} vec __attribute__((aligned(16)));

static unsigned long wrong, count;
static void check(const char *name, const void *want, const void *got, size_t size) {
    ++count;
    if (memcmp(want, got, size) && wrong++ < 20) {
        uint64_t w = 0, g = 0;
        memcpy(&w, want, size < 8 ? size : 8);
        memcpy(&g, got, size < 8 ? size : 8);
        printf("%s: %016llx, not %016llx\n", name, (unsigned long long)w, (unsigned long long)g);
    }
}

static uint64_t seed = 88172645463325252ull;
static uint64_t next(void) {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
}

/* High registers for the operands, so that the result register is another one than any input. */
#define THREE(name, insn, expression)                                                                        \
    static void name(vec n, vec m, vec a) {                                                                  \
        vec got, want;                                                                                       \
        __asm__("ldr q20, %1\n\tldr q21, %2\n\tldr q22, %3\n\tmovi v7.16b, #255\n\t" insn "\n\tstr q7, %0"   \
                : "=m"(got)                                                                                  \
                : "m"(n), "m"(m), "m"(a)                                                                     \
                : "v7", "v20", "v21", "v22");                                                                \
        for (int i = 0; i < 2; ++i)                                                                          \
            want.d[i] = expression;                                                                          \
        check(#name, &want, &got, 16);                                                                       \
    }
static uint64_t ror(uint64_t v, unsigned by) {
    return by ? v >> by | v << (64 - by) : v;
}
THREE(eor3, "eor3 v7.16b, v20.16b, v21.16b, v22.16b", n.d[i] ^ m.d[i] ^ a.d[i])
THREE(bcax, "bcax v7.16b, v20.16b, v21.16b, v22.16b", n.d[i] ^ (m.d[i] & ~a.d[i]))
THREE(rax1, "rax1 v7.2d, v20.2d, v21.2d", n.d[i] ^ ror(m.d[i], 63))
THREE(xar, "xar v7.2d, v20.2d, v21.2d, #19", ror(n.d[i] ^ m.d[i], 19))
THREE(xar0, "xar v7.2d, v20.2d, v21.2d, #0", n.d[i] ^ m.d[i])

static void rounding(double value) {
    uint64_t in, got[2];
    const float narrow = (float)value;
    uint32_t in_single, got_single[4];
    memcpy(&in, &value, 8);
    memcpy(&in_single, &narrow, 4);
#define ROUND(insn, width, mode)                                                                             \
    do {                                                                                                     \
        __asm__("movi v7.16b, #255\n\t" insn " d7, %d1\n\tstr q7, %0" : "=m"(got) : "w"(value) : "v7");      \
        const uint64_t want[2] = {frint_double(in, width, mode), 0};                                         \
        check(insn, want, got, 16);                                                                          \
        __asm__("movi v7.16b, #255\n\t" insn " s7, %s1\n\tstr q7, %0"                                        \
                : "=m"(got_single)                                                                           \
                : "w"(narrow)                                                                                \
                : "v7");                                                                                     \
        const uint32_t want_single[4] = {frint_single(in_single, width, mode), 0, 0, 0};                     \
        check(insn " s", want_single, got_single, 16);                                                       \
    } while (0)
    ROUND("frint32z", 32, FRINT_ZERO);
    ROUND("frint32x", 32, FRINT_NEAREST);
    ROUND("frint64z", 64, FRINT_ZERO);
    ROUND("frint64x", 64, FRINT_NEAREST);

    uint64_t integer, flags;
    __asm__("fjcvtzs %w0, %d2\n\tmrs %1, nzcv" : "=r"(integer), "=r"(flags) : "w"(value) : "cc");
    const double whole = isfinite(value) ? fmod(trunc(value), 4294967296.0) : 0;
    const uint32_t javascript = (uint32_t)(int64_t)whole;
    check("fjcvtzs", &javascript, &integer, 4);
    const uint64_t exact = value == (double)(int32_t)javascript && !(value == 0 && signbit(value));
    const uint64_t want_flags = exact << 30;
    check("fjcvtzs flags", &want_flags, &flags, 8);
}

int main(void) {
    static const double values[] = {0.0,
                                    -0.0,
                                    0.5,
                                    -0.5,
                                    1.5,
                                    2.5,
                                    -2.5,
                                    1.7,
                                    2147483647,
                                    2147483647.5,
                                    2147483648.0,
                                    -2147483648.0,
                                    -2147483648.5,
                                    -2147483649.0,
                                    4294967296.0,
                                    4294967301.0,
                                    1e19,
                                    -1e19,
                                    1e300,
                                    INFINITY,
                                    -INFINITY,
                                    NAN,
                                    9007199254740993.0,
                                    1e-300};
    for (unsigned i = 0; i < sizeof values / sizeof *values; ++i)
        rounding(values[i]);
    for (unsigned i = 0; i < 20000; ++i) {
        const vec n = {{next(), next()}}, m = {{next(), next()}}, a = {{next(), next()}};
        eor3(n, m, a);
        bcax(n, m, a);
        rax1(n, m, a);
        xar(n, m, a);
        xar0(n, m, a);
        double value;
        const uint64_t bits = (next() & ~(0x7ffull << 52)) | (uint64_t)(1023 - 2 + next() % 90) << 52;
        memcpy(&value, &bits, 8);
        rounding(value);
    }
    printf("%lu results, %lu wrong\n", count, wrong);
    return wrong != 0;
}
