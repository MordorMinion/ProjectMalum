/* malum-kext/display_colors.hpp against the same arithmetic in floating point (tests/test_display_colors.py) */
#include "display_colors.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace malum::display::colors;

static int g_failed;
#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) std::printf("line %d: %s\n", __LINE__, #x), ++g_failed;                                    \
    } while (0)

struct Rgb {
    double v[3];
};
static double decode(double s) {
    return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
}
static double encode(double l) {
    l = std::clamp(l, 0.0, 1.0);
    return l <= 0.0031308 ? l * 12.92 : 1.055 * std::pow(l, 1 / 2.4) - 0.055;
}
static Rgb exact(const Colors &c, Rgb in) {
    const double contrast = c.contrast / 65536.0, left = std::max(1.0 - contrast, 1 / 256.0);
    double light[3];
    for (int i = 0; i < 3; ++i)
        light[i] = decode(std::clamp(0.5 + (in.v[i] - 0.5) * (c.inverted ? -1 : 1) / left, 0.0, 1.0));
    Rgb out{};
    double mid[3];
    for (int r = 0; r < 3; ++r) {
        mid[r] = 0;
        for (int k = 0; k < 3; ++k)
            mid[r] += std::ldexp(double(c.filter.m[3 * r + k]), -32) * light[k];
    }
    for (int r = 0; r < 3; ++r) {
        double sum = 0;
        for (int k = 0; k < 3; ++k)
            sum += std::ldexp(double(c.night_shift.m[3 * r + k]), -32) * mid[k];
        out.v[r] = encode(sum);
    }
    return out;
}
static std::vector<Rgb> table(const Colors &c) {
    std::vector<Rgb> points(Table::kPoints + 1);
    uint32_t count = 0;
    Table::make(c, [&](uint32_t n, uint64_t low, uint64_t high) {
        CHECK(n == count++ && n < Table::kBytes / 16);
        CHECK(high >> 8 == 0); // 72 of the 128 bits
        const uint64_t both[2] = {low & 0xfffffffffull, low >> 36 | high << 28};
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < 3; ++k)
                points[2 * n + i].v[k] = double(both[i] >> (12 * k) & 0xfff) / 4095;
    });
    CHECK(count == Table::kBytes / 16);
    CHECK(points[Table::kPoints].v[0] == 0 && points[Table::kPoints].v[2] == 0);
    return points;
}
/* What the controller makes of it: between the eight points around a colour */
static Rgb shown(const std::vector<Rgb> &t, Rgb in) {
    int at[3];
    double part[3];
    for (int k = 0; k < 3; ++k) {
        at[k] = std::min(int(in.v[k] * 8), 7);
        part[k] = in.v[k] * 8 - at[k];
    }
    Rgb out{};
    for (int corner = 0; corner < 8; ++corner) {
        double weight = 1;
        int n = 0;
        for (int k = 2; k >= 0; --k) { // blue first
            const int bit = corner >> k & 1;
            weight *= bit ? part[k] : 1 - part[k];
            n = n * 9 + at[k] + bit;
        }
        for (int k = 0; k < 3; ++k)
            out.v[k] += weight * t[n].v[k];
    }
    return out;
}
static Matrix matrix(std::initializer_list<double> v) {
    Matrix m{};
    int i = 0;
    for (double x : v)
        m.m[i++] = std::llround(std::ldexp(x, 32));
    return m;
}
/* The largest and the mean difference in steps of 255, over the points and over colours between them */
static void compare(const char *what, const Colors &c, double most_point, double most_between,
                    double most_mean) {
    const auto t = table(c);
    double point = 0, between = 0, mean = 0;
    int n = 0;
    for (int r = 0; r < 9; ++r)
        for (int g = 0; g < 9; ++g)
            for (int b = 0; b < 9; ++b) {
                const Rgb want = exact(c, {{r / 8.0, g / 8.0, b / 8.0}});
                for (int k = 0; k < 3; ++k)
                    point = std::max(point, std::fabs(t[b * 81 + g * 9 + r].v[k] - want.v[k]) * 255);
            }
    for (int r = 0; r < 256; r += 5)
        for (int g = 0; g < 256; g += 5)
            for (int b = 0; b < 256; b += 5) {
                const Rgb in{{r / 255.0, g / 255.0, b / 255.0}}, want = exact(c, in), is = shown(t, in);
                for (int k = 0; k < 3; ++k) {
                    const double d = std::fabs(is.v[k] - want.v[k]) * 255;
                    between = std::max(between, d);
                    mean += d;
                    ++n;
                }
            }
    mean /= n;
    std::printf("%s: points %.2f, between %.1f, mean %.2f\n", what, point, between, mean);
    CHECK(point <= most_point && between <= most_between && mean <= most_mean);
}

int main() {
    CHECK(Colors{}.plain());
    CHECK(to_light(0) == 0 && to_light(65536) == kLight && to_signal(kLight) == 4095 && to_signal(-5) == 0 &&
          to_signal(0) == 0);
    for (uint32_t s = 0; s <= 4095; ++s)
        CHECK(std::abs(int(to_signal(to_light((s * 65536 + 2047) / 4095))) - int(s)) <= 1);

    uint32_t level = 7;
    CHECK(read_contrast(std::bit_cast<uint32_t>(0.0f), level) && level == 0);
    CHECK(read_contrast(std::bit_cast<uint32_t>(-0.0f), level) && level == 0);
    CHECK(read_contrast(std::bit_cast<uint32_t>(0.25f), level) && level == 16384);
    CHECK(read_contrast(std::bit_cast<uint32_t>(1.0f), level) && level == 65536);
    CHECK(read_contrast(std::bit_cast<uint32_t>(1e-30f), level) && level == 0);
    level = 9;
    for (float bad : {-0.5f, 1.5f, float(NAN), float(INFINITY)})
        CHECK(!read_contrast(std::bit_cast<uint32_t>(bad), level) && level == 9);

    Matrix m = matrix({.5, 0, 0, 0, .5, 0, 0, 0, .5});
    const Matrix before = m;
    CHECK(!read({}, m) && m == before);
    CHECK(!read({Matrix::kLargest + 1, 0, 0, 0, 1, 0, 0, 0, 1}, m) && !read({-Matrix::kLargest - 1}, m) &&
          m == before);
    CHECK(read({Matrix::kOne, 0, 0, 0, Matrix::kOne, 0, 0, 0, Matrix::kOne}, m) && m == Matrix{});

    Colors c{};
    compare("plain", c, .1, .1, .05);
    c.inverted = true;
    CHECK(!c.plain());
    compare("inverted", c, .1, .1, .05);
    c = {};
    c.night_shift = matrix({1.0, 0, 0, 0.01, 0.78, 0.005, 0.0, 0.03, 0.45});
    CHECK(!c.plain());
    compare("night shift", c, .1, 2.5, .2);
    c.filter = matrix({.2126, .7152, .0722, .2126, .7152, .0722, .2126, .7152, .0722});
    compare("grey, and night shift after it", c, .1, 3, .5);
    c = {};
    c.filter = c.night_shift = matrix({0, 1, 0, 0, 0, 1, 1, 0, 0}); // red from green and so on, twice
    const auto turned = table(c);
    CHECK(turned[8].v[0] == 0 && turned[8].v[1] == 1 && turned[8].v[2] == 0); // red becomes green
    c = {};
    c.contrast = 13107; // the bend is between two points
    CHECK(!c.plain());
    compare("contrast", c, .1, 7, 1);
    c.contrast = kFull;
    const auto hard = table(c);
    CHECK(hard[3].v[0] == 0 && hard[5].v[0] == 1); // 3/8 and 5/8 of red
    std::puts(g_failed ? "FAILED" : "ok");
    return g_failed != 0;
}
