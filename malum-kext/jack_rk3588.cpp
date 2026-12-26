// SPDX-License-Identifier: MIT
/* See jack_rk3588.hpp. Register addresses, bits and the order of the steps come from Linux v6.18 (pm-domains.c,
 * clk-rk3588.c, i2c-rk3x.c, es8328.c and the board's device tree). */

#include "jack_rk3588.hpp"
#include "i2s_out_rk3588.hpp"

namespace malum::jack {

namespace {

constexpr uint64_t kCru = 0xfd7c0000u, kPmu = 0xfd8d8000u, kIoc = 0xfd5f8000u, kI2s = 0xfe470000u;
constexpr uint64_t kDmac = 0xfea10000u, kGpio1 = 0xfec20000u, kGpio3 = 0xfec40000u, kI2c = 0xfec90000u;
constexpr uint32_t kMclkPerFrame = 256u;

/* I2C 7, used without interrupts */
constexpr uint32_t kCon = 0x00u, kClkdiv = 0x04u, kReadDevice = 0x08u, kReadRegister = 0x0cu;
constexpr uint32_t kSendCount = 0x10u, kReceiveCount = 0x14u, kIntEnable = 0x18u, kPending = 0x1cu;
constexpr uint32_t kSendData = 0x100u, kReceiveData = 0x200u;
constexpr uint32_t kConEnable = 1u, kConSendRead = 1u << 1, kConStart = 1u << 3, kConStop = 1u << 4;
constexpr uint32_t kConNakStops = 1u << 6;
constexpr uint32_t kSent = 1u << 2, kReceived = 1u << 3, kStarted = 1u << 4, kStopped = 1u << 5,
                   kNak = 1u << 6;
constexpr uint32_t kCodec = 0x11u;

struct Setting {
    uint8_t reg, value;
};
constexpr uint8_t kChipPower = 0x02u, kDacControl3 = 0x19u, kMuted = 0x24u, kPlaying = 0x20u;
constexpr Setting kSettings[] = {
    {0x08u, 0x00u},                 /* the I2S controller makes the clocks */
    {0x01u, 0x40u},                 /* switches off when it is overloaded; bit 7, for heat, reads as 0 */
    {0x03u, 0xffu},                 /* no recording */
    {0x17u, 0x20u},                 /* I2S format, 32-bit words */
    {0x18u, 0x02u},                 /* 256 clocks per frame */
    {0x1au, 0x00u}, {0x1bu, 0x00u}, /* DAC: 0 dB */
    {0x27u, 0x80u}, {0x2au, 0x80u}, /* mixers: only the DAC of the same side */
    {0x2bu, 0x80u},                 /* one frame clock for both directions */
    {0x2eu, 0x1au}, {0x2fu, 0x1au}, /* output 1, the jack: -6 dB */
    {0x30u, 0x00u}, {0x31u, 0x00u}, /* output 2, the speaker's connector: least */
    {0x04u, 0x30u},                 /* DACs and output 1 on */
};

struct State {
    MmioRegion cru, i2s, gpio1, gpio3, i2c;
    i2s_out::DmaChannel dma;
    uint32_t gpll_hz = 0u, underruns = 0u, ticks = 0u, first = 0u, reports = 0u;
    bool ready = false, playing = false, plugged = false;
} g;

bool wait_for(MmioRegion &regs, uint32_t reg, uint32_t mask, uint32_t want, uint32_t us) noexcept {
    for (uint32_t i = 0; i <= us / 5u; ++i) {
        if ((regs.rd32(reg) & mask) == want) return true;
        kpi_IODelay(5u);
    }
    return false;
}

/* Power domains start switched off, and reading a block of such a domain never ends. */
bool power_on() noexcept {
    MmioRegion pmu;
    if (!pmu.map(kPmu, 0x1000u)) return false;
    pmu.wr32(0x150u, 1u << (4u + 16u)); /* on */
    if (!wait_for(pmu, 0x290u, 1u << 19, 1u << 19, 10000u)) return false;
    pmu.wr32(0x110u, 1u << (1u + 16u)); /* and its bus */
    return wait_for(pmu, 0x118u, 1u << 17, 0u, 10000u) && wait_for(pmu, 0x120u, 1u << 17, 0u, 10000u);
}

bool i2c_wait(uint32_t what) noexcept {
    for (uint32_t i = 0; i < 400u; ++i) {
        const uint32_t pending = g.i2c.rd32(kPending);
        if (pending & kNak) break;
        if (pending & what) {
            g.i2c.wr32(kPending, what);
            return true;
        }
        kpi_IODelay(5u);
    }
    return false;
}
/* One transfer in the controller's `mode`, which `begin` sets going after the start condition. */
template <typename Begin> bool i2c_transfer(uint32_t mode, uint32_t done, Begin begin) noexcept {
    const uint32_t con = kConEnable | mode | kConNakStops;
    g.i2c.wr32(kIntEnable, 0u);
    g.i2c.wr32(kPending, 0x7fu);
    g.i2c.wr32(kCon, con | kConStart);
    bool ok = i2c_wait(kStarted);
    if (ok) {
        g.i2c.wr32(kCon, con);
        begin();
        ok = i2c_wait(done);
    }
    g.i2c.wr32(kCon, con | kConStop);
    g.i2c.wr32(kPending, kNak);
    ok = i2c_wait(kStopped) && ok;
    g.i2c.wr32(kCon, 0u);
    return ok;
}
bool codec_write(uint8_t reg, uint8_t value) noexcept {
    return i2c_transfer(0u, kSent, [&]() noexcept {
        g.i2c.wr32(kSendData,
                   kCodec << 1 | static_cast<uint32_t>(reg) << 8 | static_cast<uint32_t>(value) << 16);
        g.i2c.wr32(kSendCount, 3u);
    });
}
bool codec_read(uint8_t reg, uint8_t &value) noexcept {
    g.i2c.wr32(kReadDevice, 1u << 24 | kCodec << 1 | 1u);
    g.i2c.wr32(kReadRegister, 1u << 24 | reg);
    const bool ok = i2c_transfer(kConSendRead, kReceived, []() noexcept { g.i2c.wr32(kReceiveCount, 1u); });
    value = static_cast<uint8_t>(g.i2c.rd32(kReceiveData));
    return ok;
}

bool set_codec() noexcept {
    bool ok = codec_write(kDacControl3, kMuted) && codec_write(kChipPower, 0u);
    for (const Setting &s : kSettings)
        ok = ok && codec_write(s.reg, s.value);
    ok = ok && codec_write(0x00u, 0x07u); /* charges the capacitors quickly, */
    if (ok) kpi_IOSleep(100u);
    ok = ok && codec_write(0x00u, 0x05u); /* and keeps them so */
    for (const Setting &s : kSettings) {
        uint8_t is = 0u;
        if (!ok) break;
        if (!codec_read(s.reg, is) || is != s.value) {
            klog("[MALUM-JACK] the codec's register 0x%x is 0x%x, not 0x%x\n", s.reg, is, s.value);
            return false;
        }
    }
    return ok;
}

void amplifier(bool on) noexcept {
    g.gpio3.wr32(0x00u, 1u << (7u + 16u) | (on ? 1u << 7 : 0u)); /* GPIO 3 A7 */
}
bool plug() noexcept {
    return (g.gpio1.rd32(0x70u) >> 27 & 1u) != 0u; /* GPIO 1 D3 */
}

} // namespace

void prepare(uint32_t gpll_hz) noexcept {
    uint32_t on = 0u;
    if (!kpi_PE_parse_boot_argn("malum_jack", &on, sizeof(on)) || on != 1u) return;
    MmioRegion ioc;
    if (!power_on() || !g.cru.map(kCru, 0x1000u) || !ioc.map(kIoc, 0x1000u) || !g.i2s.map(kI2s, 0x1000u) ||
        !g.dma.regs.map(kDmac, 0x1000u) || !g.gpio1.map(kGpio1, 0x1000u) || !g.gpio3.map(kGpio3, 0x1000u) ||
        !g.i2c.map(kI2c, 0x1000u)) {
        klog("[MALUM-JACK] no power or registers\n");
        return;
    }
    g.gpll_hz = gpll_hz;
    amplifier(false);
    g.gpio3.wr32(0x08u, 1u << (7u + 16u) | 1u << 7);          /* an output */
    g.gpio1.wr32(0x0cu, 1u << (11u + 16u));                   /* the plug's switch: an input */
    ioc.wr32(0x64u, 0xf0000000u);                             /* GPIO 3 A7: GPIO */
    ioc.wr32(0x30u, 0xff000000u | 1u << 12 | 1u << 8);        /* GPIO 1 C2, C3: MCLK, SCLK */
    ioc.wr32(0x34u, 0xf0f00000u | 1u << 12 | 1u << 4);        /* C5, C7: LRCK, SDO0 */
    ioc.wr32(0x38u, 0xf0ff0000u | 0x99u);                     /* D0, D1: I2C 7; D3: GPIO */
    g.cru.wr32(0x828u, 1u << (5u + 16u) | 1u << (14u + 16u)); /* clocks of DMAC 0 and I2C 7 on */
    g.cru.wr32(0x82cu, 1u << (6u + 16u));
    g.cru.wr32(0x81cu, 0xf0u << 16);        /* and of I2S 0's transmitter */
    g.i2c.wr32(kClkdiv, 124u << 16 | 124u); /* 100 kHz from 200 MHz */
    g.ready = set_codec();
    klog("[MALUM-JACK] %s\n",
         g.ready ? "ES8388 at I2C 7, plays what HDMI plays" : "the codec does not answer");
}

bool ready() noexcept {
    return g.ready;
}

void start(uint32_t rate_hz, uint32_t ring, uint32_t ring_bytes, uint32_t start, uintptr_t code,
           uint32_t code_phys) noexcept {
    uint32_t m = 0u, n = 0u;
    if (!g.ready || !pl330::fraction(rate_hz * kMclkPerFrame, g.gpll_hz, m, n) || !g.dma.halt()) return;
    g.cru.wr32(0x360u, (1u << 9 | 0x1fu << 4) << 16); /* from the GPLL, undivided */
    g.cru.wr32(0x364u, m << 16 | n);
    g.cru.wr32(0x368u, 3u << 16 | 1u);    /* use the fraction */
    g.cru.wr32(0x370u, 3u << (2u + 16u)); /* the same for the codec */
    g.cru.wr32(0xa1cu, 1u << (7u + 16u) | 1u << 7);
    kpi_IODelay(5u);
    g.cru.wr32(0xa1cu, 1u << (7u + 16u));
    kpi_IODelay(5u);
    i2s_out::set_format(g.i2s, kMclkPerFrame);
    g.i2s.wr32(i2s_out::kDmacr, i2s_out::kTxWatermark | i2s_out::kTxDma);
    g.playing =
        g.dma.start(ring, ring_bytes, start, static_cast<uint32_t>(kI2s) + i2s_out::kTxdr, code, code_phys);
    g.i2s.wr32(i2s_out::kXfer, 1u);
    /* Its state machines have to begin anew with the clocks. */
    if (!codec_write(kChipPower, 0xf0u) || !codec_write(kChipPower, 0u) ||
        !codec_write(kDacControl3, kPlaying))
        klog("[MALUM-JACK] the codec does not answer\n");
    g.ticks = g.underruns = 0u;
    g.plugged = false;
}

void stop() noexcept {
    if (!g.playing) return;
    g.playing = false;
    amplifier(false);
    (void)codec_write(kDacControl3, kMuted);
    (void)g.dma.halt();
    g.i2s.wr32(i2s_out::kDmacr, i2s_out::kTxWatermark);
    g.i2s.wr32(i2s_out::kXfer, 0u);
}

void tick() noexcept {
    if (!g.playing) return;
    if (i2s_out::take_underrun(g.i2s)) ++g.underruns;
    if (const bool in = plug(); in != g.plugged) {
        g.plugged = in;
        amplifier(in);
        klog("[MALUM-JACK] headphones %s\n", in ? "plugged in" : "pulled out");
    }
    /* The first few times: does it run? */
    if (++g.ticks == 50u) g.first = g.dma.source();
    if (g.ticks == 60u && g.reports < 4u) {
        ++g.reports;
        klog("[MALUM-JACK] plays: DMA status 0x%x, from 0x%x to 0x%x in 10 ticks, FIFO %u, %u underruns\n",
             g.dma.status(), g.first, g.dma.source(), g.i2s.rd32(i2s_out::kFifoLevel) & 0x3fu, g.underruns);
    }
}

} // namespace malum::jack
