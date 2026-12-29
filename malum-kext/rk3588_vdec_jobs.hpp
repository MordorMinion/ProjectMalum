// SPDX-License-Identifier: MIT
#pragma once
/* One job after the other for the first core of the RK3588's video decoder, VDPU381. What the registers of a job mean is the
 * program's business (Rockchip's MPP); here is what is around them. Without the kernel, for tests.
 *
 * Copyright (c) 2020, 2021 Rockchip Electronics Co., Ltd. for what comes from Rockchip's kernel, mpp_rkvdec2.c and mpp_rkvdec2.h
 * (GPL-2.0+ or MIT, used under MIT: THIRD_PARTY_NOTICES.md): where the job's registers, the caches and the status are, and the
 * bits of the last two. Power, clocks, reset and memory unit: rk3588_vdec_power.hpp and rk3588_iommu.hpp. */

#include "rk3588_iommu.hpp"
#include "rk3588_vdec_power.hpp"
#include "rk3588_vdec_uapi.h"

#include <stdint.h>

namespace malum::vdec {

template <class Registers> class Jobs {
  public:
    /* From the beginning of the core */
    static constexpr uint32_t kRegs = 0x100u, kStatus = kRegs + VDEC_STATUS * 4u;
    static constexpr uint32_t kCacheClear[] = {0x610u, 0x650u, 0x690u},
                              kCacheMode[] = {0x61cu, 0x65cu, 0x69cu};
    static constexpr uint32_t kCacheOn = 0x13u;          /* cacheable, allocate on reads, lines of 64 bytes */
    static constexpr uint32_t kMmu[] = {0x700u, 0x740u}; /* TRM Part 1, p. 385: for reading and for writing */
    static constexpr uint32_t kRaised = 1u << 1, kReady = 1u << 2, kErrors = 0xf8u; /* the status */
    static constexpr uint32_t kControl = 11u,
                              kNoInterrupt = 1u << 4; /* a register of the job: "dec_irq_dis" */

    Registers core, pmu, cru;

    enum class Began { yes, no_power, no_memory_unit };

    bool powered() const noexcept { return powered_; }
    /* restart() failed: the last job may still write to its memory. Only restart() may be tried again. */
    bool broken() const noexcept { return broken_; }

    /* Null: it has power, and may be used. Else what did not happen. */
    template <class Env> const char *power_on(Env &env) noexcept {
        if (broken_) return restart(env);
        if (powered_) return nullptr;
        if (const char *what = vdec_power::on(pmu, cru, env)) return what;
        powered_ = true;
        core.wr32(kStatus, 0u);
        return nullptr;
    }

    /* After a job that went wrong: nothing of it writes any more, and the next one works. Null, or what did not happen. Nobody
     * else reads the core's registers meanwhile. */
    template <class Env> const char *restart(Env &env) noexcept {
        powered_ = false;
        table_ = 0u;
        const char *what = vdec_power::restart(pmu, cru, env);
        broken_ = what != nullptr;
        if (what) return what;
        powered_ = true;
        core.wr32(kStatus, 0u);
        return nullptr;
    }

    /* Starts a job in the address space whose first table is at `table`. After anything but `yes` the core needs a restart. */
    template <class Env> Began begin(uint64_t table, const vdec_job &job, Env &env) noexcept {
        if (!powered_) return Began::no_power;
        for (uint32_t mmu : kMmu) {
            if (table_ == table) { /* or another one that is at the same place by now */
                iommu::forget(core, mmu);
            } else if (!iommu::start(core, mmu, table, env)) {
                table_ = 0u;
                return Began::no_memory_unit;
            }
        }
        table_ = table;
        for (uint32_t cache : kCacheMode)
            core.wr32(cache, kCacheOn);
        for (uint32_t cache : kCacheClear)
            core.wr32(cache, 1u);
        for (uint32_t i = VDEC_FIRST; i < VDEC_REGISTERS; ++i)
            if (i != VDEC_START && (i < VDEC_STATUS || i >= VDEC_STATUS + VDEC_STATUS_COUNT))
                core.wr32(kRegs + i * 4u, i == kControl ? job.reg[i] & ~kNoInterrupt : job.reg[i]);
        env.publish(); /* what the program wrote to memory is there before the job */
        core.wr32(kRegs + VDEC_START * 4u, 1u);
        return Began::yes;
    }

    /* For who looks without having been told: the status if the job has ended, which takes it away, else 0. */
    uint32_t take_status() noexcept {
        const uint32_t status = core.rd32(kStatus);
        if ((status & kRaised) == 0u) return 0u;
        core.wr32(kStatus, 0u);
        return status;
    }
    /* The same for the interrupt handler. The line is high until the status is written, so that is done in any case. */
    uint32_t acknowledge() noexcept {
        const uint32_t status = core.rd32(kStatus);
        core.wr32(kStatus, 0u);
        return (status & kRaised) != 0u ? status : 0u;
    }
    static constexpr bool good(uint32_t status) noexcept {
        return (status & kReady) != 0u && (status & kErrors) == 0u;
    }

    /* `status`: from take_status(), or 0 if it did not end */
    void result(uint32_t status, vdec_result &out) noexcept {
        out.status[0] = status;
        for (uint32_t i = 1u; i < VDEC_STATUS_COUNT; ++i)
            out.status[i] = core.rd32(kStatus + i * 4u);
    }

  private:
    uint64_t table_; /* the one that the memory unit has, 0: none */
    bool powered_, broken_;
};

} // namespace malum::vdec
