// SPDX-License-Identifier: MIT
#pragma once
/* Clocks of the RK3588 that only the firmware may set: SCMI messages to TF-A, through the EL2 stub. Layout of the memory:
 * TF-A v2.16, drivers/scmi-msg/smt.c and clock.h; its address and the clocks' numbers: Linux, rk3588-base.dtsi and
 * rockchip,rk3588-cru.h. */

#include "vma2_kpi.hpp"

namespace malum::scmi {

inline constexpr uint32_t kSdClock = 9u;

/* One caller at a time. False if the firmware refuses, or an old stub does not pass the call on. */
inline bool set_clock_rate(uint32_t clock, uint32_t hz) noexcept {
    constexpr uint32_t kStatus = 0x04u, kFlags = 0x10u, kLength = 0x14u, kHeader = 0x18u, kPayload = 0x1cu;
    constexpr uint32_t kFree = 1u, kClockProtocol = 0x14u, kRateSet = 5u;
    static MmioRegion shared{};
    if (!shared.raw() && !shared.map(0x0010f000u, 0x1000u)) return false;
    if ((shared.rd32(kStatus) & kFree) == 0u) return false;
    shared.wr32(kFlags, 0u);
    shared.wr32(kLength, 5u * 4u); /* the header and the payload */
    shared.wr32(kHeader, kClockProtocol << 10 | kRateSet);
    shared.wr32(kPayload, 0u);
    shared.wr32(kPayload + 0x4u, clock);
    shared.wr32(kPayload + 0x8u, hz);
    shared.wr32(kPayload + 0xcu, 0u);
    shared.wr32(kStatus, 0u); /* the firmware's now */
    __asm__ volatile("dsb sy" ::: "memory");
    register uint64_t x0 __asm__("x0") = 0x82000010u;
    __asm__ volatile("hvc #0" : "+r"(x0)::"x1", "x2", "x3", "memory");
    if ((shared.rd32(kStatus) & kFree) == 0u) {
        shared.wr32(kStatus, kFree); /* nobody has looked at it */
        return false;
    }
    return shared.rd32(kPayload) == 0u;
}

} // namespace malum::scmi
