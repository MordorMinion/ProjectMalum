// SPDX-License-Identifier: MIT
#include "watchdog_rk3588.hpp"

#include "vma2_kpi.hpp"

namespace malum::watchdog {

namespace {

MmioRegion g_dog;

/* Nothing here may allocate: that can wait for memory. The gap is for the log: how close a healthy board gets to the limit. */
void feed(void *) noexcept {
    uint64_t last = now_usec();
    uint32_t told = 4u * kPeriodMs;
    for (;;) {
        kpi_IOSleep(kPeriodMs);
        g_dog.wr32(kRestart, kFeed);
        const uint64_t now = now_usec();
        const uint32_t gap = static_cast<uint32_t>((now - last) / 1000u);
        last = now;
        if (gap <= told) continue;
        told = gap;
        klog("[MALUM-WDT] longest gap: %u ms of 89000\n", gap);
    }
}

} // namespace

void start() noexcept {
    uint32_t wanted = 0u;
    if (!kpi_PE_parse_boot_argn("malum_watchdog", &wanted, sizeof(wanted)) || wanted != 1u) return;
    const char *off =
        !g_dog.map(kPhys, 0x100u) ? "no registers" : arm(g_dog, []() noexcept { udelay(1000u); });
    /* Without the thread nobody feeds it, and the board restarts once: better than a watchdog that is silently missing. */
    if (!off && !kpi_IOCreateThread(feed, nullptr)) off = "no thread: the board restarts in 89 seconds";
    if (off)
        klog("[MALUM-WDT] off: %s\n", off);
    else
        klog("[MALUM-WDT] on: a frozen board restarts after 89 seconds\n");
}

} // namespace malum::watchdog
