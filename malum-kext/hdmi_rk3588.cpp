/* The RK3588's HDMI transmitter 0 (Synopsys DW HDMI QP): hot plug detection and EDID. Registers: Linux dw-hdmi-qp.h,
 * dw_hdmi_qp-rockchip.c, pinctrl-rockchip.c. The registers 0xe0 to 0xf0 are only for writing: a read hangs the bus. */

#include "hdmi_rk3588.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace malum::display::hdmi {

uint32_t g_pixel_khz = 0u;

namespace {

constexpr uint64_t kHdmiPhys = 0xfde80000u, kGrfPhys = 0xfd58c000u, kIocPhys = 0xfd5f8000u;
constexpr uint32_t kPixelClock = 0xb8u; /* of four pixels, in kHz */
constexpr uint32_t kSclConfig = 0xe4u, kI2cReset = 0xecu, kI2cControl = 0xf4u, kI2cData = 0x10cu;
constexpr uint32_t kIntStatus = 0x3020u, kIntMask = 0x3024u, kIntClear = 0x3028u;
constexpr uint32_t kDone = 1u << 0, kNack = 1u << 2, kAll = 7u;
constexpr uint32_t kDdc = 0x50u << 5, kRead = 1u << 2;
constexpr uint32_t kGrfHpd = 0x308u, kGrfHpdPin = 0x31cu, kGrfStatus = 0x384u;
constexpr uint32_t kConnected = 1u << 16;

MmioRegion g_hdmi{}, g_grf{}, g_ioc{};

constexpr uint32_t bits(uint32_t mask, uint32_t value) noexcept {
    return mask << 16 | value;
}

/* One byte of the EDID; kDone when it is there */
uint32_t read_byte(uint32_t at, uint8_t &to) noexcept {
    g_hdmi.wr32(kI2cControl, kDdc);
    g_hdmi.wr32(kIntClear, kAll);
    g_hdmi.wr32(kI2cControl, kDdc | at << 12 | kRead);
    uint32_t status = 0u;
    for (uint32_t t = 0u; t < 400u && status == 0u; ++t) {
        udelay(25u);
        status = g_hdmi.rd32(kIntStatus) & (kDone | kNack);
    }
    to = static_cast<uint8_t>(g_hdmi.rd32(kI2cData));
    return status;
}

bool read_block(uint8_t *to, uint32_t block) noexcept {
    uint8_t sum = 0u;
    uint32_t i = 0u,
             status = read_byte(block * 128u, sum); /* the first one after a reset has an old result */
    for (sum = 0u; i < 128u; ++i) {
        status = read_byte(block * 128u + i, to[i]);
        if (status != kDone) break;
        sum = static_cast<uint8_t>(sum + to[i]);
    }
    g_hdmi.wr32(kI2cControl, kDdc);
    g_hdmi.wr32(kIntClear, kAll);
    if (i == 128u && sum == 0u) return true;
    klog("[MALUM-HDMI] EDID block %u: %u bytes, status 0x%x, sum 0x%x\n", block, i, status, sum);
    return false;
}

} // namespace

bool start() noexcept {
    if (!g_hdmi.map(kHdmiPhys, 0x4000u) || !g_grf.map(kGrfPhys, 0x1000u) || !g_ioc.map(kIocPhys, 0x2000u) ||
        g_hdmi.rd32(0u) != 0x48515458u) {
        klog("[MALUM-HDMI] no transmitter\n");
        return false;
    }
    /* GPIO1_A5 hpd, without the pull-down that hides it, GPIO4_B7 scl, GPIO4_C0 sda */
    g_ioc.wr32(0x24u, bits(0xf0u, 0x50u));
    g_ioc.wr32(0x1110u, bits(3u << 10, 0u));
    g_ioc.wr32(0x8cu, bits(0xf000u, 0x5000u));
    g_ioc.wr32(0x90u, bits(0xfu, 5u));
    g_grf.wr32(kGrfHpdPin, bits(1u << 12, 1u << 12));
    /* The state shows only when its interrupt is not masked, here and for the data channel. Nothing takes them. */
    g_grf.wr32(kGrfHpd, bits(3u << 12, 1u << 12));
    g_hdmi.wr32(kI2cReset, 1u);
    g_hdmi.wr32(kSclConfig, 0x085c085cu);
    g_hdmi.wr32(kIntMask, kAll);
    kpi_IOSleep(20u); /* the detection is filtered */
    return true;
}

bool connected() noexcept {
    return g_grf.valid() && (g_grf.rd32(kGrfStatus) & kConnected) != 0u;
}

uint32_t read_edid(uint8_t (&edid)[kEdidBytes]) noexcept {
    mem_zero(edid, sizeof(edid));
    if (!connected() || !read_block(edid, 0u) || edid[0] != 0u || edid[1] != 0xffu || edid[7] != 0u)
        return 0u;
    return edid[126] != 0u && read_block(edid + 128u, 1u) ? 256u : 128u;
}

uint32_t counted_khz() noexcept {
    return g_hdmi.valid() ? g_hdmi.rd32(kPixelClock) * 4u : 0u;
}

} // namespace malum::display::hdmi
