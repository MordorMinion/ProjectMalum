#pragma once
/* The colours that macOS gives a whole display: Night Shift, and in Accessibility the Color Filters, the display contrast and
 * Invert Colors. The RK3588's display controller has a table for them, with 9 x 9 x 9 colours and what to show for each; between
 * them it interpolates. All that it shows goes through that, so nothing is drawn again and the GPU has no work with it.
 *
 * What the calls of macOS 27.2.1 mean, and that contrast and inversion come before the matrices and work on the sRGB signal, is
 * from Pectin (github.com/Cosmo/pectin, 2aef36e, 2f9a18b and bc4962e, drivers/display/tint.hpp) by Cosmo, MIT. The table is
 * described in Rockchip's manual (RK3588 TRM V1.0 Part 2, 7.4.7.5 and VOP2_POST0_3D_LUT_CTRL).
 *
 * No kernel dependencies and no floating point at run time, for tests/display_colors_driver.cpp. */

#include <stdint.h>

namespace malum::display::colors {

/* Rows for red, green and blue out, signed 32.32, for linear light. */
struct Matrix {
    static constexpr int64_t kOne = 1LL << 32, kLargest = 16 * kOne;
    int64_t m[9] = {kOne, 0, 0, 0, kOne, 0, 0, 0, kOne};

    constexpr bool operator==(const Matrix &other) const noexcept {
        for (uint32_t i = 0u; i < 9u; ++i)
            if (m[i] != other.m[i]) return false;
        return true;
    }
    /* This one after `first` */
    constexpr Matrix after(const Matrix &first) const noexcept {
        Matrix out{};
        for (uint32_t i = 0u; i < 9u; ++i) {
            __int128 sum = kOne / 2;
            for (uint32_t k = 0u; k < 3u; ++k)
                sum += static_cast<__int128>(m[i / 3u * 3u + k]) * first.m[3u * k + i % 3u];
            out.m[i] = static_cast<int64_t>(sum >> 32);
        }
        return out;
    }
};

/* False: not a matrix to apply. One with only zeros would show nothing, and macOS sends it before it has a real one. */
constexpr bool read(const int64_t (&from)[9], Matrix &out) noexcept {
    bool any = false;
    for (int64_t v : from) {
        if (v > Matrix::kLargest || v < -Matrix::kLargest) return false;
        any = any || v != 0;
    }
    if (!any) return false;
    for (uint32_t i = 0u; i < 9u; ++i)
        out.m[i] = from[i];
    return true;
}

constexpr uint32_t kFull = 65536u; /* the highest contrast */

/* The contrast comes as the bits of a float from 0 to 1. */
constexpr bool read_contrast(uint32_t bits, uint32_t &out) noexcept {
    if (bits == 1u << 31) bits = 0u;      /* -0 */
    if (bits > 0x3f800000u) return false; /* more than 1, negative or not a number */
    const uint32_t down = 134u - (bits >> 23);
    out = down < 32u ? ((bits & 0x7fffffu) | 0x800000u) >> down : 0u;
    return true;
}

struct Colors {
    Matrix night_shift{}, filter{};
    uint32_t contrast = 0u;
    bool inverted = false;

    constexpr bool plain() const noexcept {
        return contrast == 0u && !inverted && night_shift == Matrix{} && filter == Matrix{};
    }
};

/* sRGB's curve: the light of kSteps + 1 signals in units of 2^-24. Computed by the compiler. */
constexpr uint32_t kSteps = 1024u, kLight = 1u << 24;
struct Curve {
    uint32_t light[kSteps + 1u];
};
constexpr Curve make_curve() noexcept {
    Curve curve{};
    for (uint32_t i = 0u; i <= kSteps; ++i) {
        const double signal = static_cast<double>(i) / kSteps;
        double light = signal / 12.92;
        if (signal > 0.04045) { /* x^2.4 = x^2 * (x^0.2)^2 */
            const double x = (signal + 0.055) / 1.055;
            double root = 1.0;
            for (int n = 0; n < 24; ++n)
                root -= (root * root * root * root * root - x) / (5.0 * root * root * root * root);
            light = x * x * root * root;
        }
        curve.light[i] = static_cast<uint32_t>(light * kLight + 0.5);
    }
    return curve;
}
inline constexpr Curve kCurve = make_curve();

/* `signal`: 0 to 65536 */
constexpr uint32_t to_light(uint32_t signal) noexcept {
    const uint32_t i = signal / (65536u / kSteps), rest = signal % (65536u / kSteps);
    if (i >= kSteps) return kLight;
    return kCurve.light[i] + (kCurve.light[i + 1u] - kCurve.light[i]) * rest / (65536u / kSteps);
}

/* The signal for that light, with the 12 bits of the table's numbers */
constexpr uint32_t to_signal(int64_t light) noexcept {
    if (light <= 0) return 0u;
    if (light >= kLight) return 4095u;
    uint32_t low = 0u, high = kSteps;
    while (high - low > 1u) {
        const uint32_t middle = (low + high) / 2u;
        (kCurve.light[middle] <= light ? low : high) = middle;
    }
    const uint64_t rest = static_cast<uint64_t>(light) - kCurve.light[low],
                   step = kCurve.light[high] - kCurve.light[low];
    return static_cast<uint32_t>(((low * step + rest) * 4095u + step * kSteps / 2u) / (step * kSteps));
}

/* Contrast and inversion: macOS cuts off half of the level at either end and stretches the rest. */
constexpr uint32_t tone(const Colors &colors, uint32_t signal) noexcept {
    const int64_t left = kFull - colors.contrast < 256u ? 256 : kFull - colors.contrast;
    const int64_t from = (static_cast<int64_t>(signal) - 32768) * (colors.inverted ? -1 : 1);
    const int64_t out = 32768 + from * 65536 / left;
    return out < 0 ? 0u : out > 65536 ? 65536u : static_cast<uint32_t>(out);
}

/* The table: the n-th point is for blue n / 81, green n / 9 % 9 and red n % 9, and has 12 bits of each, red at the bottom. That
 * blue comes first is measured; the manual does not say it. */
struct Table {
    static constexpr uint32_t kSide = 9u, kPoints = kSide * kSide * kSide;
    static constexpr uint32_t kBytes = (kPoints + 1u) / 2u * 16u; /* two points in each 16 bytes */

    /* put(n, low, high): the two 64-bit words of the n-th 16 bytes */
    template <class Put> static void make(const Colors &colors, Put put) noexcept {
        const Matrix both = colors.night_shift.after(colors.filter);
        uint32_t light[kSide];
        for (uint32_t i = 0u; i < kSide; ++i)
            light[i] = to_light(tone(colors, i * (65536u / (kSide - 1u))));
        uint64_t held = 0u;
        for (uint32_t n = 0u; n <= kPoints; ++n) { /* one more: the second half of the last 16 bytes */
            uint64_t point = 0u;
            if (n < kPoints) {
                const int64_t in[3] = {light[n % kSide], light[n / kSide % kSide],
                                       light[n / (kSide * kSide)]};
                for (uint32_t row = 0u; row < 3u; ++row) {
                    __int128 sum = Matrix::kOne / 2;
                    for (uint32_t k = 0u; k < 3u; ++k)
                        sum += static_cast<__int128>(both.m[3u * row + k]) * in[k];
                    point |= static_cast<uint64_t>(to_signal(static_cast<int64_t>(sum >> 32))) << (12u * row);
                }
            }
            if (n % 2u == 0u)
                held = point;
            else
                put(n / 2u, held | point << 36, point >> 28);
        }
    }
};

} // namespace malum::display::colors
