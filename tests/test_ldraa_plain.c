/* Every LDRAA and LDRAB against its plain load, by decoding both. */
#include "el0_translate.h"
#include <stdio.h>

static int decode(uint32_t w, int *back, int *offset, unsigned *rn, unsigned *rt) {
    *rn = w >> 5 & 31, *rt = w & 31, *back = 0;
    if ((w & 0xffc00000u) == 0xf9400000u)
        return *offset = (int)(w >> 10 & 0xfff) * 8, 1; /* LDR, unsigned offset */
    if ((w & 0xffe00000u) != 0xf8400000u) return 0;
    *offset = (int)(w >> 12 & 0x1ff) - (int)(w >> 12 & 0x100) * 2;
    if ((w & 0xc00u) == 0xc00u) return *back = 1;
    return (w & 0xc00u) == 0; /* LDUR */
}

int main(void) {
    unsigned replaced = 0, kept = 0;
    for (uint32_t m = 0; m < 2; m++)
        for (int imm = -512; imm < 512; imm++)
            for (uint32_t back = 0; back < 2; back++)
                for (uint32_t rn = 0; rn < 32; rn++)
                    for (uint32_t rt = 0; rt < 32; rt++) {
                        const uint32_t s = ((uint32_t)imm >> 9 & 1) << 22, i9 = ((uint32_t)imm & 0x1ff) << 12;
                        const uint32_t w = 0xf8200400u | m << 23 | s | i9 | back << 11 | rn << 5 | rt;
                        uint32_t out = 0;
                        if (!ldraa_plain(w, &out)) {
                            const int fits = back ? imm * 8 >= -256 && imm * 8 <= 255 : imm * 8 >= -256;
                            if (fits && !(back && rn == rt && rn != 31))
                                return printf("%08x has a plain load\n", w), 1;
                            kept++;
                            continue;
                        }
                        int b, o;
                        unsigned n, t;
                        if (!decode(out, &b, &o, &n, &t) || b != (int)back || o != imm * 8 || n != rn ||
                            t != rt)
                            return printf("%08x became %08x\n", w, out), 1;
                        replaced++;
                    }
    /* and nothing else: plain loads, the atomics that share the first bits, other pointer authentication */
    const uint32_t others[] = {0xf9400000u, 0xf8400c00u, 0xf8600800u, 0xf8200000u,
                               0xf8208000u, 0xd65f0fffu, 0xdac11800u};
    for (unsigned i = 0; i < sizeof others / sizeof *others; i++) {
        uint32_t out;
        if (ldraa_plain(others[i], &out)) return printf("%08x is no LDRAA\n", others[i]), 1;
    }
    /* Only right after the LDR that reads its base register: 0xf8205d09 is ldraa x9, [x8, #40]!, from libc++abi. */
    const struct {
        uint32_t before, w;
        int is;
    } pairs[] = {
        {0xf9400268u, 0xf8205d09u, 1},                                /* ldr x8, [x19] */
        {0xf9400c08u, 0xf8205d09u, 1},                                /* ldr x8, [x0, #24] */
        {0xf9400269u, 0xf8205d09u, 0},                                /* ldr x9, [x19] */
        {0xb9400268u, 0xf8205d09u, 0},                                /* ldr w8, [x19] */
        {0xf9000268u, 0xf8205d09u, 0},                                /* str x8, [x19] */
        {0xd503201fu, 0xf8205d09u, 0}, {0xf940027fu, 0xf82e57ffu, 0}, /* ldr xzr, [x19] and a load from sp */
    };
    for (unsigned i = 0; i < sizeof pairs / sizeof *pairs; i++)
        if (ldraa_after_ldr(pairs[i].before, pairs[i].w) != pairs[i].is) return printf("pair %u\n", i), 1;
    /* What another core has put there runs again, and what no core has put there does not. */
    const uint32_t again[] = {0xf9401509u, 0xf8428d09u, 0xf85f8109u, 0x1e6200bfu};
    for (unsigned i = 0; i < sizeof again / sizeof *again; i++)
        if (!replaced_word(again[i])) return printf("%08x is run natively\n", again[i]), 1;
    const uint32_t never[] = {0xf8205d09u, 0x1e6841ffu, 0x19400000u, 0xd500401fu, 0xce000000u, 0u};
    for (unsigned i = 0; i < sizeof never / sizeof *never; i++)
        if (replaced_word(never[i])) return printf("%08x would trap for ever\n", never[i]), 1;
    printf("%u replaced, %u kept\n", replaced, kept);
    return 0;
}
