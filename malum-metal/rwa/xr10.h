/* MTLPixelFormatBGR10_XR, which no GPU but Apple's has: ten bits for each of blue, green and red, where 384 is 0 and 894 is 1. The
 * daemon keeps such pictures as MTLPixelFormatBGR10A2Unorm. What is below 0 or above 1 is lost, as on a display with eight bits. */
#ifndef MALUM_XR10_H
#define MALUM_XR10_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { XR10_FORMAT = 554, XR10_KEPT_AS = 94, XR10_COLOURS = 8 | 4 | 2 /* MTLColorWriteMask without alpha */ };

static inline uint32_t xr10_channel(uint32_t code) {
    return code <= 384u ? 0u : code >= 894u ? 1023u : ((code - 384u) * 1023u + 255u) / 510u;
}
/* The format has no alpha: it reads as 1. */
static inline uint32_t xr10_pixel(uint32_t p) {
    return 3u << 30 | xr10_channel(p >> 20 & 1023u) << 20 | xr10_channel(p >> 10 & 1023u) << 10 |
           xr10_channel(p & 1023u);
}

/* The rows without gaps between them, to be freed. NULL: no memory */
static inline uint8_t *xr10_rows(const uint8_t *from, unsigned w, unsigned h, size_t pitch) {
    uint8_t *to = malloc((size_t)w * h * 4u);
    for (unsigned y = 0; to && y < h; y++)
        for (unsigned x = 0; x < w; x++) {
            uint32_t p;
            memcpy(&p, from + y * pitch + 4u * x, sizeof p);
            p = xr10_pixel(p);
            memcpy(to + 4u * ((size_t)y * w + x), &p, sizeof p);
        }
    return to;
}
#endif
