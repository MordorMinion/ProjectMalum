#pragma once
/* The RK3588's display controller shows a window (Esmart) in another size than it has in memory. The registers' values for that,
 * after Linux v6.18 (vop2_setup_scale). Pure code, tested by tests/vop_scale_driver.cpp. */
#include <stdint.h>

namespace malum::display::vop {

struct Scale {
    uint32_t region; /* bits 9:8 of the region's control: only each 2nd or 4th line is read */
    uint32_t control, factors;
};

constexpr uint32_t kNone = 0u, kUp = 1u, kDown = 2u; /* what happens to an axis */
constexpr uint32_t kBilinear = 1u, kBicubic = 2u;    /* and how; the latter only when it grows */
constexpr uint32_t kRegionMask = 3u << 8;

constexpr uint32_t scale_factor(uint32_t from, uint32_t to) noexcept {
    if (from == to || from < 2u || to < 2u) return 0u;
    const uint32_t shift = from > to ? 12u : 16u, a = (from - 1u) << shift, b = to - 1u;
    const uint32_t factor = (a + b - 1u) / b - 1u;
    return factor > 0xffffu ? 0xffffu : factor;
}

/* False: the controller cannot. Sizes up to 4096. */
constexpr bool scale(uint32_t width, uint32_t height, uint32_t to_width, uint32_t to_height,
                     Scale &out) noexcept {
    out = {};
    if (width < 16u || height < 16u || width > 4096u || height > 4096u || to_width < 16u || to_height < 16u ||
        width > to_width * 8u || height > to_height * 8u || to_width > width * 8u ||
        to_height > height * 8u || (width > to_width && to_width % 2u != 0u))
        return false;
    if (height >= 4u * to_height) {
        out.region = 2u << 8;
        height /= 4u;
    } else if (height >= 2u * to_height) {
        out.region = 1u << 8;
        height /= 2u;
    }
    const uint32_t x = width == to_width ? kNone : width < to_width ? kUp : kDown;
    const uint32_t y = height == to_height ? kNone : height < to_height ? kUp : kDown;
    out.control = x | (x == kUp ? kBicubic : kBilinear) << 2 | y << 4 | kBilinear << 6;
    out.factors = scale_factor(width, to_width) | scale_factor(height, to_height) << 16;
    return true;
}

} // namespace malum::display::vop
