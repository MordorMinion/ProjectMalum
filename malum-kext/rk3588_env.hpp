// SPDX-License-Identifier: MIT
#pragma once
/* The kernel's side of what rk3588_iommu.hpp and rk3588_vdec_power.hpp ask for: how to wait. */

#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace malum {

struct KernelEnv {
    template <class F> bool wait(uint32_t us, F done) noexcept {
        return platform::wait_us_until(us, 1u, done);
    }
    void delay(uint32_t us) noexcept { udelay(us); }
};

} // namespace malum
