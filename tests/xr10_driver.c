/* Runs malum-metal/rwa/xr10.h. Built and started by test_xr10.py. */
#include "xr10.h"

#include <stdio.h>

static int fail(const char *what) {
    printf("FAIL %s\n", what);
    return 1;
}

int main(void) {
    if (xr10_channel(0) != 0 || xr10_channel(384) != 0 || xr10_channel(894) != 1023 ||
        xr10_channel(1023) != 1023)
        return fail("the ends");
    for (uint32_t code = 385; code <= 894; code++) {
        const double want = (code - 384) / 510.0, got = xr10_channel(code) / 1023.0;
        if (got - want > 0.0005 || want - got > 0.0005) return fail("a value between");
    }
    /* red 1, green 0, blue in the middle, and two bits that say nothing */
    if (xr10_pixel(894u << 20 | 384u << 10 | 639u) != (3u << 30 | 1023u << 20 | xr10_channel(639)))
        return fail("the order of the colours");
    const uint32_t rows[2][3] = {{894u, 384u, ~0u}, {384u, 894u, ~0u}}; /* the third column is a gap */
    uint8_t *kept = xr10_rows((const uint8_t *)rows, 2, 2, sizeof rows[0]);
    const uint32_t want[4] = {3u << 30 | 1023u, 3u << 30, 3u << 30, 3u << 30 | 1023u};
    const int same = kept && !memcmp(kept, want, sizeof want);
    free(kept);
    if (!same) return fail("rows with a gap");
    puts("ok");
    return 0;
}
