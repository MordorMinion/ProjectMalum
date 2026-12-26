// SPDX-License-Identifier: MIT
/* See usb_c_rk3588.hpp. The bootloader has started the controller and the transceiver, for a plug that is not turned
 * (boards/rk3588-common/u-boot). Register addresses and bits: Linux v6.18 (rst-rk3588.c, phy-rockchip-usbdp.c, dwc3/core.h,
 * pinctrl-rockchip.c, clk-rk3588.c) and the board's device tree; the order of the steps of a turn: measured on the board. */

#include "usb_c_rk3588.hpp"
#include "apple_usb.hpp"
#include "i2c_rk3588.hpp"
#include "malum_platform.hpp"
#include "usb_c_port.hpp"
#include "vma2_kpi.hpp"

namespace malum::usb_c {

namespace {

constexpr uint64_t kUsb = 0xfc000000u, kPhy = 0xfed88000u, kCru = 0xfd7c0000u, kI2c = 0xfec80000u;
constexpr uint64_t kGpio4 = 0xfec50000u, kIoc = 0xfd5f8000u, kPmuIoc = 0xfd5f4000u;

constexpr uint32_t kGlobals = 0xc000u, kSynopsysId = 0x120u, kUsb3Pipe = 0x2c0u, kPipeReset = 1u << 31;
constexpr uint32_t kPhyResets = 0xa08u, kInit = 1u << 8, kCmnAndLane = 3u << 9; /* SOFTRST_CON02 */
constexpr uint32_t kLanes = 0x288u, kPll = 0x350u, kPllLocked = 3u << 6;
constexpr uint32_t kReceiver0 = 0xb84u, kReceiver2 = 0x1b84u, kReceiverLocked = 1u;
constexpr uint32_t kSupplyPin = 1u << 8; /* GPIO 4 B0 */

struct Io {
    MmioRegion usb, phy, cru, gpio4; /* usb: the controller's global registers */
    i2c::Master<MmioRegion, kpi_IODelay> i2c;
    bool flipped = false;

    bool read(uint8_t r, uint8_t &value) noexcept { return i2c.read(kAddress, r, value); }
    bool write(uint8_t r, uint8_t value) noexcept { return i2c.write(kAddress, r, value); }
    void pause() noexcept { kpi_IOSleep(5u); }
    void supply(bool on) noexcept { gpio4.wr32(0x00u, kSupplyPin << 16 | (on ? kSupplyPin : 0u)); }

    /* Lanes 0 and 1 are at one side of the plug and 2 and 3 at the other; those that are not for USB would be for
     * DisplayPort. The transceiver only starts its clock while the controller holds its side in reset, as an empty port lets
     * it sleep. */
    bool set_lanes(bool flip) noexcept {
        const uint32_t control = usb.rd32(kUsb3Pipe) & ~kPipeReset;
        usb.wr32(kUsb3Pipe, control | kPipeReset);
        cru.wr32(kPhyResets, (kInit | kCmnAndLane) << 16 | kInit | kCmnAndLane);
        phy.wr32(kLanes, flip ? 0x30u : 0xc0u);
        kpi_IODelay(10u);
        cru.wr32(kPhyResets, kInit << 16);
        kpi_IODelay(10u);
        cru.wr32(kPhyResets, kCmnAndLane << 16);
        bool locked = false;
        for (uint32_t i = 0; i < 20u && !locked; ++i) {
            kpi_IOSleep(1u);
            locked = (phy.rd32(kPll) & kPllLocked) == kPllLocked &&
                     (phy.rd32(flip ? kReceiver2 : kReceiver0) & kReceiverLocked) != 0u;
        }
        usb.wr32(kUsb3Pipe, control);
        flipped = flip;
        if (!locked)
            klog("[MALUM-USBC] the transceiver does not lock (PLL 0x%x, receivers 0x%x 0x%x): USB 2 only\n",
                 phy.rd32(kPll), phy.rd32(kReceiver0), phy.rd32(kReceiver2));
        return locked;
    }
    void turn(bool flip) noexcept {
        if (flip != flipped) (void)set_lanes(flip);
    }
} g_io;
Port<Io> g_port{g_io};

bool open_registers() noexcept {
    MmioRegion ioc, pmu_ioc;
    if (!g_io.usb.map(kUsb + kGlobals, 0x1000u) || !g_io.phy.map(kPhy, 0x2000u) ||
        !g_io.cru.map(kCru, 0x1000u) || !g_io.gpio4.map(kGpio4, 0x1000u) ||
        !g_io.i2c.regs.map(kI2c, 0x1000u) || !ioc.map(kIoc, 0x1000u) || !pmu_ioc.map(kPmuIoc, 0x1000u))
        return false;
    g_io.supply(false);
    g_io.gpio4.wr32(0x08u, kSupplyPin << 16 | kSupplyPin); /* an output */
    ioc.wr32(0x88u, 0xfu << 16);                           /* and GPIO */
    g_io.cru.wr32(0x828u, 1u << (13u + 16u));              /* clocks of I2C 6 on */
    g_io.cru.wr32(0x82cu, 1u << (5u + 16u));
    pmu_ioc.wr32(0x08u, 0xf0008000u); /* GPIO 0 C7 and D0: as the other table says, */
    pmu_ioc.wr32(0x0cu, 0x000f0008u);
    ioc.wr32(0x14u, 0xf0009000u); /* which is I2C 6 */
    ioc.wr32(0x18u, 0x000f0009u);
    g_io.i2c.set_speed(390u);
    return true;
}

/* What can be tried with an empty port. Nobody else's 5 V may be there. */
void try_all() noexcept {
    uint8_t before = 0u, on = 0u, after = 0u;
    const bool turned = g_io.set_lanes(true), back = g_io.set_lanes(false);
    (void)g_io.read(reg::kStatus0, before);
    if ((before & kVbus) == 0u) {
        g_io.supply(true);
        kpi_IOSleep(50u);
        (void)g_io.read(reg::kStatus0, on);
        g_io.supply(false);
        kpi_IOSleep(500u);
        (void)g_io.read(reg::kStatus0, after);
    }
    klog("[MALUM-USBC] tried: lanes %s and %s, 5 V %s, %s after it\n", turned ? "turned" : "NOT turned",
         back ? "back" : "NOT back",
         (before & kVbus) != 0u ? "of somebody else"
         : (on & kVbus) != 0u   ? "arrive"
                                : "DO NOT ARRIVE",
         (after & kVbus) != 0u ? "STILL THERE" : "gone");
}

void watch(void *) noexcept {
    /* A turn while Apple's driver resets the controller would disturb it. */
    for (uint32_t i = 0; !apple_usb::runs(kUsb); ++i) {
        if (i == 1200u) {
            klog("[MALUM-USBC] nobody runs the controller: the port stays off\n");
            return;
        }
        kpi_IOSleep(kPollMs);
    }
    if (!g_port.start()) {
        klog("[MALUM-USBC] the FUSB302 does not answer any more\n");
        return;
    }
    bool failed = false;
    for (;;) {
        kpi_IOSleep(kPollMs);
        const bool changed = g_port.step();
        if (g_port.failed() != failed) {
            failed = !failed;
            klog("[MALUM-USBC] the FUSB302 %s\n", failed ? "does not answer" : "answers again");
        }
        if (!changed) continue;
        if (g_port.state() == State::attached)
            klog("[MALUM-USBC] a device, plug %s: 5 V on\n", g_port.flipped() ? "turned" : "not turned");
        else if (g_port.state() == State::refused)
            klog("[MALUM-USBC] no 5 V with this device: off until it is pulled out\n");
        else if (g_port.state() == State::draining)
            klog("[MALUM-USBC] pulled out: 5 V off\n");
    }
}

} // namespace

void start() noexcept {
    uint64_t mode = 0u, bar = 0u;
    if (!kpi_PE_parse_boot_argn("malum_usbc", &mode, sizeof(mode)) || mode == 0u) return;
    if (!kpi_PE_parse_boot_argn("malum_xhci_bar2", &bar, sizeof(bar)) || bar != kUsb || !open_registers()) {
        klog("[MALUM-USBC] malum_usbc needs malum_xhci_bar2=0xfc000000\n");
        return;
    }
    if (const uint32_t id = g_io.usb.rd32(kSynopsysId); id >> 16 != 0x5533u && id >> 16 != 0x3331u) {
        klog("[MALUM-USBC] the bootloader has not started the controller\n");
        return;
    }
    uint8_t with = 0u, without = 0u;
    const bool seen = g_port.check(with, without);
    const bool locked = g_io.set_lanes(false);
    if (mode == 2u && seen) try_all();
    klog("[MALUM-USBC] FUSB302 at I2C 6 %s (0x%x 0x%x), transceiver %s\n",
         seen ? "measures its own resistor" : "does NOT measure it", with, without,
         locked ? "locked" : "NOT locked");
    if (seen) (void)kpi_IOCreateThread(watch, nullptr);
}

} // namespace malum::usb_c
