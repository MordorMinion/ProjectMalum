#pragma once
/* The RK3588's temperature sensors and the levels of a fan without a tachometer: what fan_rk3588.cpp and
 * tests/fan_rk3588_driver.cpp share. */

#include <stdint.h>

namespace malum::fanctl {

/* top, A76 0-1, A76 2-3, A55, center, GPU, NPU */
inline constexpr uint32_t kSensors = 7u;

struct Reading {
    bool ok;
    uint32_t millic;
};

/* A sensor's code as a temperature, 0 for all below 0 C. Points: rk3588_code_table in Linux'
 * drivers/thermal/rockchip_thermal.c; its ends are what a sensor says that does not measure. */
constexpr Reading reading(uint32_t code) noexcept {
    constexpr struct {
        int32_t code, millic;
    } kPoints[] = {{215, -40000}, {285, 25000}, {350, 85000}, {395, 125000}};
    const auto c = static_cast<int32_t>(code & 0x1ffu);
    if (c <= kPoints[0].code || c >= kPoints[3].code) return {false, 0u};
    const uint32_t i = c < kPoints[1].code ? 0u : c < kPoints[2].code ? 1u : 2u;
    const auto &a = kPoints[i], &b = kPoints[i + 1u];
    const int32_t t = a.millic + (c - a.code) * (b.millic - a.millic) / (b.code - a.code);
    return {true, t > 0 ? static_cast<uint32_t>(t) : 0u};
}

/* The hottest place of the chip. One sensor that does not measure makes the reading a failed one: it may be the hottest. */
constexpr Reading hottest(const uint32_t (&codes)[kSensors]) noexcept {
    uint32_t max = 0u;
    for (const uint32_t code : codes) {
        const Reading r = reading(code);
        if (!r.ok) return {false, 0u};
        if (r.millic > max) max = r.millic;
    }
    return {true, max};
}

/* A fan at rest may not start at a low level, and nobody would notice: it gets one step at full speed first. */
constexpr uint32_t started(uint32_t level, uint32_t before) noexcept {
    return level != 0u && before == 0u ? 255u : level;
}

} // namespace malum::fanctl
