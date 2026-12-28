#pragma once
/* The registers of Rockchip's IOMMU, as the video decoder and the display controller have it. Its tables: vdec_mmu.hpp.
 * Registers and the order of the steps: Linux, rockchip-iommu.c (GPL-2.0; docs/rk3588/licensing.md). */

#include "malum_platform.hpp"

namespace malum::iommu {

constexpr uint32_t kDirectory = 0x00u, kStatus = 0x04u, kCommand = 0x08u, kFault = 0x0cu, kRaw = 0x14u,
                   kClear = 0x18u, kGating = 0x24u;
constexpr uint32_t kEnablePaging = 0u, kEnableStall = 2u, kZap = 4u, kReset = 6u; /* kCommand */
constexpr uint32_t kPaging = 1u << 0, kStalled = 1u << 2;                         /* kStatus */

/* It forgets the entries it has read. */
inline void zap(const MmioRegion &regs, uint32_t at) noexcept {
    regs.wr32(at + kCommand, kZap);
}

/* The IOMMU with its registers at `at` uses this directory (an entry of vdec_mmu.hpp) from now on. */
inline bool start(const MmioRegion &regs, uint32_t at, uint32_t directory) noexcept {
    const auto becomes = [&](uint32_t bit) {
        return platform::wait_us_until(1000u, 1u, [&] { return (regs.rd32(at + kStatus) & bit) != 0u; });
    };
    if ((regs.rd32(at + kStatus) & kPaging) != 0u) {
        regs.wr32(at + kCommand, kEnableStall);
        if (!becomes(kStalled)) return false;
    }
    regs.wr32(at + kCommand, kReset);
    if (!platform::wait_us_until(1000u, 1u, [&] { return regs.rd32(at + kDirectory) == 0u; })) return false;
    regs.wr32(at + kDirectory, directory);
    regs.wr32(at + kGating, regs.rd32(at + kGating) | 1u << 31);
    zap(regs, at);
    regs.wr32(at + kCommand, kEnablePaging);
    return becomes(kPaging);
}

} // namespace malum::iommu
