/* Clock and power domain of the RK3588's GPU. Sequence: see mali_rk3588.cpp, whose source names Rockchip's
 * pm_domains.c for this part (GPL-2.0; docs/rk3588/licensing.md). */

#include "mali_rk3588.hpp"
#include "malum_platform.hpp"
#include "pl330_ring.hpp"
#include "vma2_kpi.hpp"

namespace malum::mali {

namespace {

using platform::wait_us_until;

constexpr uint64_t kPmuPhys = 0xfd8d8000u;
constexpr uint64_t kCruPhys = 0xfd7c0000u;

/* PMU, power domain 12. Upper half-word: write enables. */
constexpr uint32_t kPmuIdleReq = 0x10cu, kPmuIdleAck = 0x118u, kPmuIdle = 0x120u, kPmuPower = 0x14cu;
constexpr uint32_t kPmuStatus = 0x290u, kPmuGpuOn = 1u << 1;
/* CRU: source (bits 5-7) and divider of clk_gpu_src; the gates of clk_gpu_src, clk_gpu, clk_gpu_coregroup, clk_gpu_stacks */
constexpr uint32_t kCruSel158 = 0x578u, kCruGate66 = 0x908u;
constexpr uint32_t kGpuUngate = 0xd2u << 16;
/* The PLLs run anyway, at the rates U-Boot sets. How fast the GPU may go depends on its supply, which only the
 * bootloader can set. Voltages: Linux' rk3588-opp.dtsi. */
constexpr struct {
    uint32_t mhz, source, divider;
} kClocks[] = {
    {198u, 0u, 6u},  {297u, 0u, 4u}, {396u, 0u, 3u}, {594u, 0u, 2u}, /* GPLL, 675 mV */
    {702u, 4u, 1u},                                                  /* SPLL, 750 mV */
    {750u, 1u, 2u},                                                  /* CPLL, 750 mV */
    {1000u, 2u, 1u},                                                 /* AUPLL, 850 mV */
};
/* U-Boot's `rkcpu gpu 1000 850` raises the supply and then sets the audio PLL, so that this rate tells of both. */
constexpr uint32_t kCruAupll = 0x180u;

} // namespace

bool supply_on(uint32_t mhz) noexcept {
    MmioRegion pmu{}, cru{};
    if (!pmu.map(kPmuPhys, 0x400u) || !cru.map(kCruPhys, 0x1000u)) return false;
    if (mhz == 1000u && pl330::rockchip_pll_hz(cru.rd32(kCruAupll), cru.rd32(kCruAupll + 4u),
                                               cru.rd32(kCruAupll + 8u)) != 1000000000u) {
        klog("[MALUM-MALI] the bootloader has not prepared 1000 MHz: 750\n");
        mhz = 750u;
    }
    bool known = false;
    for (const auto &clock : kClocks)
        if (clock.mhz == mhz) {
            cru.wr32(kCruSel158, 0xffu << 16 | clock.source << 5 | (clock.divider - 1u));
            known = true;
        }
    if (!known) {
        klog("[MALUM-MALI] malum_mali_mhz=%u is not a clock of the GPU\n", mhz);
        return false;
    }
    cru.wr32(kCruGate66, kGpuUngate);
    if ((pmu.rd32(kPmuStatus) & kPmuGpuOn) == 0u) {
        pmu.wr32(kPmuPower, 1u << 16);
        if (!wait_us_until(10000u, 10u, [&] { return (pmu.rd32(kPmuStatus) & kPmuGpuOn) != 0u; }))
            return false;
    }
    pmu.wr32(kPmuIdleReq, 1u << 16);
    /* Reading a GPU register while the bus is still idle would hang the CPU. */
    return wait_us_until(10000u, 10u,
                         [&] { return ((pmu.rd32(kPmuIdleAck) | pmu.rd32(kPmuIdle)) & 1u) == 0u; });
}

} // namespace malum::mali
