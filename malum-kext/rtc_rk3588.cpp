// SPDX-License-Identifier: MIT
/* The clock chip of RK3588 boards (see rtc_rk3588.hpp). The pins and the controller are those of the boards' device trees:
 * i2c6m0, GPIO 0 D0 and C7. Without a battery at the board's connector the chip knows the time only while the board has power.
 * The clocks' gates: Linux, clk-rk3588.c (GPL-2.0; docs/rk3588/licensing.md). */

#include "rtc_rk3588.hpp"
#include "i2c_rk3588.hpp"
#include "rtc_hym8563.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace malum::rtc {

namespace {

constexpr uint64_t kCru = 0xfd7c0000u, kPmu2Ioc = 0xfd5f4000u, kBusIoc = 0xfd5f8000u, kI2c6 = 0xfec80000u;

using Bus = i2c::Master<MmioRegion, kpi_IODelay>;
Bus g_bus{};
Hym8563<Bus> g_chip{g_bus};
IOLock *g_lock = nullptr; /* there once the chip has answered */

bool connect() noexcept {
    MmioRegion cru, pmu2, bus;
    if (!cru.map(kCru, 0x1000u) || !pmu2.map(kPmu2Ioc, 0x1000u) || !bus.map(kBusIoc, 0x1000u) ||
        !g_bus.regs.map(kI2c6, 0x1000u))
        return false;
    cru.wr32(0x828u, 1u << (13u + 16u)); /* clocks on: the bus's and the controller's, 200 MHz */
    cru.wr32(0x82cu, 1u << (5u + 16u));
    cru.wr32(0x398u, 1u << (11u + 16u));
    /* Functions above 7 of these pins: 8 at the PMU's side, and the number here */
    pmu2.wr32(0x08u, 0xf0000000u | 8u << 12);
    pmu2.wr32(0x0cu, 0x000f0000u | 8u);
    bus.wr32(0x14u, 0xf0000000u | 9u << 12);
    bus.wr32(0x18u, 0x000f0000u | 9u);
    g_bus.set_speed(100u);
    return true;
}

} // namespace

uint32_t read_chip() noexcept {
    uint32_t on = 0u, epoch = 0u;
    if (!kpi_PE_parse_boot_argn("malum_rtc", &on, sizeof(on)) || on != 1u || !connect()) return 0u;
    const auto is = g_chip.read(epoch);
    if (is == Hym8563<Bus>::Is::Silent) {
        klog("[MALUM-RTC] the clock chip does not answer\n");
        return 0u;
    }
    g_lock = kpi_IOLockAlloc();
    if (is == Hym8563<Bus>::Is::Right) return epoch;
    klog("[MALUM-RTC] the clock chip was without power and has no time yet\n");
    return 0u;
}

bool store_chip(uint32_t epoch) noexcept {
    if (!g_lock) return false;
    const platform::ScopedIoLock lock(g_lock);
    const bool ok = g_chip.write(epoch);
    klog("[MALUM-RTC] the clock chip %s %u\n", ok ? "is set to" : "did not take", epoch);
    return ok;
}

} // namespace malum::rtc
