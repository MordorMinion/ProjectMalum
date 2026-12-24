/* FEAT_FRINTTS in integers: FRINT32Z, FRINT32X, FRINT64Z and FRINT64X round a floating-point value to an integer that fits
 * into 32 or 64 bits. NaN, infinity and what does not fit become the most negative such integer. */
#ifndef MALUM_FRINT_H
#define MALUM_FRINT_H

#include <stdint.h>

enum { FRINT_NEAREST = 0, FRINT_UP = 1, FRINT_DOWN = 2, FRINT_ZERO = 3 }; /* as FPCR.RMode */

/* A double as bits. `width` is 32 or 64. */
static inline uint64_t frint_double(uint64_t value, unsigned width, unsigned mode) {
    const uint64_t sign = value & 1ULL << 63, one = 1023ULL << 52;
    const uint64_t lowest = 1ULL << 63 | (uint64_t)(1023u + width - 1u) << 52;
    const int exponent = (int)(value >> 52 & 0x7ffu) - 1023;
    uint64_t magnitude = value ^ sign, whole;
    int up;                                    /* away from zero */
    if (exponent >= (int)width) return lowest; /* NaN and infinity, too */
    if (exponent < 52) {
        /* what is below the point: `rest`, compared with a half */
        const uint64_t mask = exponent < 0 ? 0u : (1ULL << (52 - exponent)) - 1u;
        const uint64_t rest = exponent < 0 ? magnitude : magnitude & mask;
        const uint64_t half = exponent < 0 ? one - (1ULL << 52) : 1ULL << (51 - exponent);
        const int odd = exponent == 0 || (exponent > 0 && (magnitude >> (52 - exponent) & 1u) != 0u);
        whole = exponent < 0 ? 0u : magnitude & ~mask;
        up = mode == FRINT_NEAREST ? rest > half || (rest == half && odd)
             : mode == FRINT_UP    ? rest != 0u && sign == 0u
             : mode == FRINT_DOWN  ? rest != 0u && sign != 0u
                                   : 0;
        /* adding to the bits carries into the exponent as it should */
        magnitude = !up ? whole : exponent < 0 ? one : whole + mask + 1u;
    }
    /* The range is not symmetric: the lowest integer fits, its negative does not. */
    if (magnitude >= (lowest ^ 1ULL << 63) && (sign | magnitude) != lowest) return lowest;
    return sign | magnitude;
}

/* The same for a float, by way of a double, which holds every float and every result */
static inline uint32_t frint_single(uint32_t value, unsigned width, unsigned mode) {
    const uint32_t exponent = value >> 23 & 0xffu, fraction = value & 0x7fffffu;
    const uint64_t sign = (uint64_t)(value >> 31) << 63;
    uint64_t wide = sign;
    if (exponent == 0xffu)
        wide |= 0x7ffULL << 52;
    else if (exponent != 0u)
        wide |= (uint64_t)(exponent + 1023u - 127u) << 52 | (uint64_t)fraction << 29;
    else if (fraction != 0u)
        wide |= 1ULL << 52; /* as far from the next integer as any other tiny value */
    wide = frint_double(wide, width, mode);
    const uint32_t result = (uint32_t)(wide >> 63) << 31;
    if (wide << 1 == 0u) return result;
    return result | ((uint32_t)(wide >> 52 & 0x7ffu) - 1023u + 127u) << 23 |
           (uint32_t)(wide >> 29 & 0x7fffffu);
}

#endif
