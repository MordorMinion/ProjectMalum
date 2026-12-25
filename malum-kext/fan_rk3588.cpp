/* The fan and the temperature of an RK3588 board, instead of fan_pi5.cpp with --nvme-only.
 *
 * The bootloader starts both: the sensors, with the reset of the chip when one of them gets too hot, and the PWM output of
 * the fan (malum_fan_pwm). This file only reads the sensors and changes the duty cycle, so clocks, pins, polarity and the
 * reset are as they were set for the board. The policy is that of the Raspberry Pi 5, in fan_control.hpp. The fan has no
 * tachometer: nothing here knows whether it turns.
 *
 * Registers: Linux' drivers/thermal/rockchip_thermal.c (rk3588_tsadc_data) and drivers/pwm/pwm-rockchip.c (pwm_data_v3). */

#include "fan_rk3588.hpp"
#include "fan_control.hpp"
#include "malum_platform.hpp"
#include "vc_mailbox.hpp"
#include "vma2_kpi.hpp"

namespace malum::fan {

namespace {

constexpr uint64_t kTsadcPhys = 0xfec00000u;
constexpr uint32_t kAutoCon = 0x04u, kAutoRuns = 1u << 0;
constexpr uint32_t kShutCru = 0x1cu, kData = 0x2cu;

constexpr uint32_t kPwmPeriod = 0x04u, kPwmDuty = 0x08u, kPwmCtrl = 0x0cu;
constexpr uint32_t kPwmRuns = 3u; /* on, continuous */
constexpr uint32_t kPwmLock = 1u << 6;

MmioRegion g_tsadc, g_pwm;
fanctl::Controller g_ctl; /* the thread's */
uint32_t g_period;
uint32_t g_level, g_millic; /* these three for query_telemetry() */
bool g_regulated;

fanctl::Reading temperature() noexcept {
    uint32_t codes[fanctl::kSensors];
    for (uint32_t i = 0u; i < fanctl::kSensors; ++i)
        codes[i] = g_tsadc.rd32(kData + 4u * i);
    return fanctl::hottest(codes);
}

/* The new duty cycle begins with the next period: locked, the block goes on with the old one. */
void set_level(uint32_t level) noexcept {
    const uint32_t ctrl = g_pwm.rd32(kPwmCtrl);
    g_pwm.wr32(kPwmCtrl, ctrl | kPwmLock);
    g_pwm.wr32(kPwmDuty, g_period * level / 255u);
    g_pwm.wr32(kPwmCtrl, ctrl & ~kPwmLock);
    __atomic_store_n(&g_level, level, __ATOMIC_RELAXED);
}

void regulate(void *) noexcept {
    for (;;) {
        kpi_IOSleep(fanctl::kPollMs);
        const fanctl::Reading t = temperature();
        const auto now = static_cast<uint32_t>(now_usec() / 1000u);
        const fanctl::Outputs out = g_ctl.step({now, t.ok, t.millic, 0u, false});
        __atomic_store_n(&g_millic, t.ok ? t.millic : 0u, __ATOMIC_RELAXED);
        const uint32_t level = fanctl::started(out.duty, g_level);
        if (level != g_level) set_level(level);
        if (out.log_now)
            klog("[MALUM-FAN] %u.%u C%s -> %u/255%s%s%s\n", t.millic / 1000u, t.millic % 1000u / 100u,
                 t.ok ? "" : " (a sensor does not measure)", out.duty,
                 (out.flags & fanctl::kFlagSpinUp) ? " [start]" : "",
                 (out.flags & fanctl::kFlagTempFail) ? " [no temperature]" : "",
                 (out.flags & fanctl::kFlagOvertemp) ? " [too hot]" : "");
    }
}

} // namespace

bool init() noexcept {
    uint64_t pwm = 0u;
    if (!kpi_PE_parse_boot_argn("malum_fan_pwm", &pwm, sizeof(pwm)) || pwm == 0u) return false;
    if (!g_tsadc.map(kTsadcPhys, 0x200u) || !g_pwm.map(pwm, 0x10u)) return false;
    g_period = g_pwm.rd32(kPwmPeriod);
    const uint32_t ctrl = g_pwm.rd32(kPwmCtrl), duty = g_pwm.rd32(kPwmDuty);
    if ((ctrl & kPwmRuns) != kPwmRuns || g_period == 0u || g_period > 0x1000000u) {
        klog("[MALUM-FAN] the bootloader did not start the fan's PWM (control 0x%x, period %u): left alone\n",
             ctrl, g_period);
        return false;
    }
    if ((g_tsadc.rd32(kAutoCon) & kAutoRuns) == 0u || !temperature().ok) {
        klog("[MALUM-FAN] the temperature sensors do not measure: the fan stays at %u of %u\n", duty,
             g_period);
        return false;
    }
    char arg[16] = {};
    const bool have_arg = kpi_PE_parse_boot_argn("malum_fan", arg, sizeof(arg) - 1) != 0;
    const fanctl::ModeChoice choice = fanctl::select_mode(have_arg ? arg : nullptr, 0u);
    if (choice.unknown_arg) klog("[MALUM-FAN] unknown malum_fan='%s'\n", arg);
    klog("[MALUM-FAN] mode %s; was %u of %u; reset of the chip when too hot: %s\n",
         fanctl::mode_name(choice.mode), duty, g_period, g_tsadc.rd32(kShutCru) & 0x7fu ? "yes" : "NO");
    g_ctl.reset(choice.mode, false, static_cast<uint32_t>(now_usec() / 1000u));
    set_level(255u);
    g_regulated = kpi_IOCreateThread(regulate, nullptr) != nullptr;
    return g_regulated;
}

void query_telemetry(Telemetry &out) noexcept {
    mem_zero(&out, sizeof(out));
    if (!g_regulated) return;
    out.temp_millic = __atomic_load_n(&g_millic, __ATOMIC_RELAXED);
    out.duty = __atomic_load_n(&g_level, __ATOMIC_RELAXED);
    out.active = true;
    out.automatic = true;
}

/* without a tachometer there is no speed to ask for */
bool set_manual_mode(bool) noexcept {
    return false;
}
bool set_target_rpm(uint32_t) noexcept {
    return false;
}
bool set_test_mode(bool) noexcept {
    return false;
}

} // namespace malum::fan
