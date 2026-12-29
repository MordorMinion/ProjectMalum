// SPDX-License-Identifier: MIT
#pragma once
/* The RK3588's hardware watchdog: it restarts the board when macOS is frozen.
 *
 * It counts 0x7fffffff cycles of 24 MHz, 89 seconds, and resets the chip then. A kernel thread starts the count again every five
 * seconds; its priority is above that of every ordinary program. So the board restarts when kernel threads have not run for 89
 * seconds. A desktop, a program or a disk that hangs does not count: the kernel still runs.
 *
 * Registers: RK3588 TRM Part 1 V1.0, chapter 17.4.2, pp. 1405-1406. Once it counts, only a reset stops it. */
#include <stdint.h>

namespace malum::watchdog {

inline constexpr uint64_t kPhys = 0xfeaf0000ULL; /* the one for the normal world, WDT_NS */
inline constexpr uint32_t kControl = 0x0u;       /* bit 0: counts; bit 1: an interrupt first */
inline constexpr uint32_t kRange = 0x4u;
inline constexpr uint32_t kCounter = 0x8u;
inline constexpr uint32_t kRestart = 0xcu;
inline constexpr uint32_t kCounts = 1u << 0, kInterruptFirst = 1u << 1;
inline constexpr uint32_t kLongest = 15u;
inline constexpr uint32_t kFeed = 0x76u;
inline constexpr uint32_t kPeriodMs = 5000u;

/* Null when it counts now, or why it does not. `wait` lets a millisecond pass. */
template <class Registers, class Wait> const char *arm(Registers &dog, Wait wait) noexcept {
    /* A kernel that is only tried out has it from U-Boot, to get the board back whatever happens. */
    if (dog.rd32(kControl) & kCounts) return "it counts already, for somebody else";
    dog.wr32(kRange, kLongest);
    dog.wr32(kControl, (dog.rd32(kControl) & ~kInterruptFirst) | kCounts);
    dog.wr32(kRestart, kFeed); /* only now the range counts */
    const uint32_t before = dog.rd32(kCounter);
    wait();
    return dog.rd32(kCounter) < before ? nullptr : "it does not count";
}

/* Once the startup disk is found; only with malum_watchdog=1. */
void start() noexcept;

} // namespace malum::watchdog
