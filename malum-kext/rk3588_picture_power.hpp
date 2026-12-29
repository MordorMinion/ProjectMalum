// SPDX-License-Identifier: MIT
/* Power, clocks and reset of two parts of the RK3588: its AV1 decoder, and RGA3_0, the first core of its 2D engine.
 *
 * Written from TASK.md, from the manual and from rk3588_vdec_power.hpp only. The manual is Rockchip RK3588 TRM
 * Part 1, V1.0, 9 March 2022. "p. 1195" is a page of it, as printed at its foot. "[M]" is a measurement, "[S]" a
 * wish, both from TASK.md. "Q3" is point 3 of QUESTIONS.md. */
#pragma once
#include "rk3588_vdec_power.hpp" /* the PMU's registers, PD_VDPU, and the steps of section 7.5.3 */
#include <stdint.h>

namespace malum::picture_power { /* what the two have in common; drivers call av1_power and rga_power below */

using vdec_power::change;
using vdec_power::until;
namespace pmu_reg = vdec_power::pmu_reg;

/* ---- Registers of the CRU, which begins at 0xFD7C0000 (pp. 18, 29) ---- */
namespace cru_reg {
inline constexpr uint32_t rga_speed = 0x0490;  /* p. 90, CRU_CLKSEL_CON100; shared with RGA2 */
inline constexpr uint32_t av1_speed = 0x058C;  /* p. 108, CRU_CLKSEL_CON163 */
inline constexpr uint32_t rga_gates = 0x08B4;  /* pp. 146-147, CRU_GATE_CON45: 1 stops a clock; shared */
inline constexpr uint32_t av1_gates = 0x0910;  /* pp. 162-163, CRU_GATE_CON68: 1 stops a clock */
inline constexpr uint32_t rga_resets = 0x0AB4; /* p. 189, CRU_SOFTRST_CON45: 1 holds in reset; shared */
inline constexpr uint32_t av1_resets = 0x0B10; /* p. 198, CRU_SOFTRST_CON68: 1 holds in reset */
} // namespace cru_reg

/* How long a part without a bus unit gets to end what it has begun on the bus, after its core has stopped. The
 * manual has no number, and nothing to ask (Q2). 100 us are 75000 periods of the core's clock. */
inline constexpr uint32_t drain_us = 100;

/* Both parts are in VD_LOGIC (table 7-1, p. 1094), as is the bus with the CRU (p. 1097), so that one is on while this
 * runs. VD_VCODEC is not needed. PD_AV1 and PD_RGA30 are inside of PD_VDPU, which has to have power before them
 * (figure 7-2, p. 1092; table 7-2 and the text above it, p. 1268). */
struct Part {
    vdec_power::Domain domain; /* .bus is 0 if it has no bus unit */
    const char *not_idle, *not_off;
    uint32_t speed_reg, speed_mask, speed;
    uint32_t gate_reg, gates;
    uint32_t core_gate; /* only for a part without a bus unit: the gate that stops its core */
    uint32_t reset_reg, resets;
};

/* PD_AV1 has the bus unit BIU_AV1 (table 7-1, p. 1094). */
inline constexpr Part av1{
    {1u << 12, /* pp. 1195 and 1206, pd_av1 */
     1u << 11, /* pp. 1239 and 1265, pd_av1 */
     1u << 9,  /* pp. 1180, 1184 and 1187, av1 */
     "PD_AV1: the power did not come on", "PD_AV1: the memory repair did not end",
     "PD_AV1: the bus unit did not leave its idle state"},
    "PD_AV1: the bus unit did not become idle",
    "PD_AV1: the power did not go off",
    cru_reg::av1_speed, /* p. 108; a divider's field holds the divisor less one */
    3u << 7 | 3u << 5 | 0x1Fu,
    0u << 7 |              /* pclk_av1_root_sel, 8:7: clk_matrix_200m_src */
        0u << 5 | (3 - 1), /* aclk_av1_root_sel, 6:5: GPLL, 1188 MHz [M]; _div, 4:0: 396 MHz [S] */
    cru_reg::av1_gates,    /* p. 163 */
    1u << 0 |              /* aclk_av1_root_en */
        1u << 1 |          /* aclk_av1_biu_en */
        1u << 2 |          /* aclk_av1_en */
        1u << 3 |          /* pclk_av1_root_en */
        1u << 4 |          /* pclk_av1_biu_en */
        1u << 5,           /* pclk_av1_en */
    0,
    cru_reg::av1_resets, /* p. 198 */
    1u << 1 |            /* aresetn_av1_biu */
        1u << 2 |        /* aresetn_av1 */
        1u << 4 |        /* presetn_av1_biu */
        1u << 5};        /* presetn_av1 */

/* PD_RGA30 has RGA3_0 in it and nothing else: no bus unit (table 7-1, p. 1094). The lists of bus units (p. 1091) and
 * the registers for them (pp. 1179-1187) have only the one of the other core, BIU_RGA31. */
inline constexpr Part rga{
    {1u << 11, /* pp. 1195 and 1206, pd_rga30 */
     1u << 10, /* pp. 1239 and 1265, pd_rga30 */
     0,        /* none */
     "PD_RGA30: the power did not come on", "PD_RGA30: the memory repair did not end", nullptr},
    nullptr,
    "PD_RGA30: the power did not go off",
    cru_reg::rga_speed, /* p. 90. Bits 7:0 are RGA2's and stay as they are */
    7u << 13 | 0x1Fu << 8,
    1u << 13 | (2 - 1) << 8, /* clk_rga3_0_core_sel, 15:13: CPLL, 1500 MHz [M]; _div, 12:8: 750 MHz [S] */
    cru_reg::rga_gates,      /* p. 147. Bits 9:0 are RGA2's, IEP's and the JPEG units' */
    1u << 10 |               /* hclk_rga3_0_en */
        1u << 11 |           /* aclk_rga3_0_en */
        1u << 12,            /* clk_rga3_0_core_en */
    1u << 12,                /* clk_rga3_0_core_en */
    cru_reg::rga_resets,     /* p. 189. Bits 9:0 are the others' again */
    1u << 10 |               /* hresetn_rga3_0 */
        1u << 11 |           /* aresetn_rga3_0 */
        1u << 12};           /* resetn_rga3_0_core */

/* The clocks of PD_VDPU's bus unit and their roots, p. 146, without the ones for the JPEG decoder. Its bus unit can
 * answer only with a clock, and p. 1269 wants that clock for parts further in. They are only ever let run, never
 * stopped, as others need them too. Their speed is not touched (Q5). */
inline constexpr uint32_t outer_gates = 1u << 0 | /* aclk_vdpu_root_en */
                                        1u << 1 | /* aclk_vdpu_low_root_en */
                                        1u << 2 | /* hclk_vdpu_root_en */
                                        1u << 4 | /* aclk_vdpu_biu_en */
                                        1u << 5 | /* aclk_vdpu_low_biu_en */
                                        1u << 6;  /* hclk_vdpu_biu_en */

/* The speed first, then the gates. The CRU is not in a domain that is switched here (table 7-1, p. 1097: CRU_NS is in
 * ALIVE), so this may come before the power. `stopped` are the gates that are to be closed. */
template <class Registers> void clocks(Registers &cru, const Part &p, uint32_t stopped) noexcept {
    change(cru, p.speed_reg, p.speed_mask, p.speed);
    change(cru, vdec_power::cru_reg::vdpu_gates, outer_gates, 0); /* p. 146 */
    change(cru, p.gate_reg, p.gates, stopped);
}

template <class Registers, class Env>
const char *on(Registers &pmu, Registers &cru, Env &env, const Part &p) noexcept {
    const vdec_power::Domain &outer = vdec_power::vdpu, &own = p.domain;
    clocks(cru, p, 0);

    /* The outer domain, before the one inside of it: p. 1268. If it is on, it stays as it is. */
    if (const char *what = vdec_power::has_power(pmu, outer.power) ? vdec_power::repair_end(pmu, outer, env)
                                                                   : vdec_power::power_up(pmu, outer, env))
        return what;
    if (const char *what = vdec_power::bus_resume(pmu, outer, env)) return what;

    if (!vdec_power::has_power(pmu, own.power)) {
        /* Nothing on p. 31 says that power which comes back to a domain resets what is in it, so this does (Q1). The
         * reset is asked for while there is no power yet: the part never runs with what its flip-flops wake up with. */
        change(cru, p.reset_reg, p.resets, p.resets);
        if (const char *what = vdec_power::power_up(pmu, own, env))
            return what; /* p. 1269, flow 3, steps 1 to 3 */
    } else if (const char *what = vdec_power::repair_end(pmu, own, env)) {
        return what;
    }
    /* A reset passes "sync logic" (figure 2-2, p. 31), so it gets time with power and clocks, before and after. */
    env.delay(vdec_power::settle_us);
    change(cru, p.reset_reg, p.resets, 0); /* before the bus unit has to answer */
    env.delay(vdec_power::settle_us);
    /* pp. 1269-1270, flow 3, steps 4 and 5: "If BIU interface does not exist, skip this step" */
    return own.bus ? vdec_power::bus_resume(pmu, own, env) : nullptr;
}

template <class Registers, class Env>
const char *restart(Registers &pmu, Registers &cru, Env &env, const Part &p) noexcept {
    const vdec_power::Domain &own = p.domain;
    if (vdec_power::has_power(pmu, own.power)) {
        /* All of it in reset, with power: the call before this one switched the power off and on, and then gave up. No
         * job has run since, and a bus unit in reset may not answer. on() goes on from there. */
        if ((cru.rd32(p.reset_reg) & p.resets) == p.resets) return on(pmu, cru, env, p);

        /* p. 1269, flow 1, "Software power down flow" */
        clocks(cru, p, p.core_gate); /* what is under way on the bus can end only with a clock */
        if (own.bus) {
            change(pmu, pmu_reg::idle_request, own.bus, own.bus);           /* step 1; p. 1180 */
            if (!until(pmu, env, pmu_reg::idle_answer, own.bus, own.bus) || /* step 2; p. 1184 */
                !until(pmu, env, pmu_reg::idle_state, own.bus, own.bus))    /* step 2; p. 1187 */
                return p.not_idle;
        } else {
            /* "If BIU interface does not exist, skip this step": the manual lets the power go at once. The clock of the
             * core has been stopped above, so that it begins nothing new, and the side of the bus, which still has its
             * clocks, gets time for the rest. That is a precaution and no proof (Q2). */
            env.delay(drain_us);
        }
        change(pmu, pmu_reg::power_switch, own.power, own.power); /* step 3; p. 1195 */
    }
    if (!until(pmu, env, pmu_reg::power_state, own.power, own.power)) return p.not_off; /* step 4; p. 1206 */
    return on(pmu, cru, env, p);
}

} // namespace malum::picture_power

/* ---- What the drivers call ----
 *
 * on(): the part can be used from now on. Null, or a short text that says what did not happen. May be called when all
 * or some of it is on already: what is on is neither switched off nor reset. Not after a restart() that failed: then
 * only restart() again, as on() would let the old job go on.
 *
 * restart(): after a job that did not end, or ended with an error. Afterwards nothing of the old job writes to memory
 * any more, the part has lost all its state, its memory unit's too, and the next job works. PD_VDPU stays on, and other
 * parts go on working meanwhile. Null, or what did not happen. If it fails, the old job may still have memory in its
 * hands, and restart() may be called again.
 *
 * Neither touches the part's own registers. Other parts may be switched by other code at the same time, but nobody
 * calls two of these for the same part at once [S]. */

namespace malum::av1_power { /* the AV1 decoder */
template <class Registers, class Env> const char *on(Registers &pmu, Registers &cru, Env &env) noexcept {
    return picture_power::on(pmu, cru, env, picture_power::av1);
}
template <class Registers, class Env> const char *restart(Registers &pmu, Registers &cru, Env &env) noexcept {
    return picture_power::restart(pmu, cru, env, picture_power::av1);
}
} // namespace malum::av1_power

namespace malum::rga_power { /* the 2D engine, RGA3_0 */
template <class Registers, class Env> const char *on(Registers &pmu, Registers &cru, Env &env) noexcept {
    return picture_power::on(pmu, cru, env, picture_power::rga);
}
template <class Registers, class Env> const char *restart(Registers &pmu, Registers &cru, Env &env) noexcept {
    return picture_power::restart(pmu, cru, env, picture_power::rga);
}
} // namespace malum::rga_power
