/* Start of the drivers on RK3588 boards (see rk3588_entry.hpp). */

#include "rk3588_entry.hpp"
#include "accel_rk3588.hpp"
#include "apple_usb.hpp"
#include "cores_rk3588.hpp"
#include "display_rk3588.hpp"
#include "dwmmc_rk3588.hpp"
#include "eth_rtl8125.hpp"
#include "hdmi_audio_bcm2712.hpp"
#include "mali_rk3588.hpp"
#include "nvme_bcm2712.hpp"
#include "rtc_boot.hpp"
#include "shutdown_pi5.hpp"
#include "smc_pi5.hpp"
#include "trap_census.hpp"
#include "usb2_rk3588.hpp"
#include "usb_c_rk3588.hpp"
#include "vc_mailbox.hpp"
#include "vma2_kpi.hpp"
#include "xhci_rp1.hpp"
#include "vdec_rk3588.hpp"
#include "watchdog_rk3588.hpp"

namespace malum::rk3588 {

namespace {

/* The number in a boot-arg, 0 when it is absent. */
uint64_t arg(const char *name) noexcept {
    uint64_t value = 0u;
    return kpi_PE_parse_boot_argn(name, &value, sizeof(value)) ? value : 0u;
}

} // namespace

void start_clock() noexcept {
    const uint64_t epoch = arg("malum_epoch");
    if (epoch != 0u || arg("malum_rtc") == 1u) (void)rtc::register_boot_clock(epoch);
}

void start_drivers() noexcept {
    if (const uint64_t bar = arg("malum_nvme_bar")) {
        if (nvme::register_nvme_at(bar)) udelay(300000u);
    }

    (void)fan::init(); /* only with malum_fan_pwm */
    cores::start();    /* only with A55 cores in the device tree */

    static constexpr const char *kEthBars[] = {"malum_eth_bar", "malum_eth_bar2"};
    for (uint32_t unit = 0; unit < 2u; ++unit)
        if (const uint64_t bar = arg(kEthBars[unit])) (void)rtl8125::register_ethernet_at(bar, unit);

    const uint64_t usb0 = arg("malum_xhci_bar"), usb1 = arg("malum_xhci_bar2");
    if (!apple_usb::selected() && (usb0 != 0u || usb1 != 0u))
        (void)xhci::register_usb_at(usb0, usb1, arg("malum_usb_dma"));

    if (const uint64_t pool = arg("malum_usb2_dma")) (void)usb2::start(pool);
    usb_c::start(); /* only with malum_usbc */

    if (const uint64_t vop = arg("malum_vop"))
        (void)display::register_rk3588_display(vop, arg("malum_vop_fb"));

    bool gpu = false;
    if (const uint64_t memory = arg("malum_mali_mem")) {
        uint32_t mhz = 198u;
        (void)kpi_PE_parse_boot_argn("malum_mali_mhz", &mhz, sizeof(mhz));
        const mali::Memory buffers{arg("malum_mali_pool"), arg("malum_mali_pool_size"), arg("malum_mali_gap"),
                                   arg("malum_mali_gap_size"), arg("malum_mali_borrow")};
        gpu = mali::start(memory, buffers, mhz) && mali::register_service();
    }
    if (arg("malum_cpu_gfx") == 1u) (void)accel::register_accelerator(gpu);
    (void)vdec::start(); /* only with malum_vdec=1 */

    (void)hdmi_audio::register_device(); /* only with malum_hdmi_audio=1 */

    fan::Telemetry sensors{};
    fan::query_telemetry(sensors);
    if (sensors.active) (void)smc::start(); /* its temperature is the fan's */

    /* Last, so every driver it quiesces at halt or restart already exists. */
    (void)shutdown::register_quiesce();
    /* Before the root mounts, so that the EL1 shim's switches are fixed before any program runs. */
    (void)trap_census::configure_shim();
    (void)trap_census::start(); /* only with malum_trapstat=1 */
}

void root_found() noexcept {
    dwmmc::start(); /* only with malum_sd=1 */
    /* Only with malum_watchdog=1. Not earlier: a freeze before this would come at every start, and the board would restart for ever
     * instead of showing where it stopped. */
    watchdog::start();
}

} // namespace malum::rk3588
