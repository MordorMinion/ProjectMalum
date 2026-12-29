// SPDX-License-Identifier: MIT
//
// I2S5 of the RK3588, which feeds HDMI TX0, and its clock.
//
// Source: [R1] Rockchip RK3588 TRM Part 1 V1.0. The pages are those printed at the foot of the page.
// Q<n> is a point of QUESTIONS.md: the manual leaves it open. [M] is a measurement that the task gives.
//
// I2S5 is one of the I2S/PCM/TDM controllers ([R1] p. 1511), so its registers are those of section 22.4.4 "Part 1", pp. 1525-1541,
// which names I2S5. The summary for the simple controllers, p. 1518, names it as well: Q3.
//
// The order of the calls: prepare, then the transmitter, then the DMA channel, then run. The FIFO fills before the first word goes.
#pragma once

#include <stdint.h>

namespace malum::i2s_out {

constexpr uint32_t fifo_address = 0xfddf0000 + 0x24; /* I2S5_8CH, [R1] p. 20; TXDR, p. 1536 */
constexpr uint32_t dma_request = 2;                  /* I2S5_8CH_TX of DMAC2, [R1] p. 1315 */

namespace detail {

/* CRU */
constexpr uint32_t gpll_con0 = 0x1c0;  /* [R1] p. 56 */
constexpr uint32_t gpll_con1 = 0x1c4;  /* [R1] p. 57 */
constexpr uint32_t gpll_con2 = 0x1c8;  /* [R1] p. 57 */
constexpr uint32_t clksel_140 = 0x530; /* [R1] pp. 101-102 */
constexpr uint32_t clksel_141 = 0x534; /* [R1] p. 102 */
constexpr uint32_t clksel_142 = 0x538; /* [R1] p. 102 */
constexpr uint32_t gate_10 = 0x828;    /* [R1] p. 119 */
constexpr uint32_t gate_62 = 0x8f8;    /* [R1] p. 158 */
constexpr uint32_t reset_62 = 0xaf8;   /* [R1] pp. 195-196 */

/* The bits of gate 62, 1 is off: [R1] pp. 158-159 */
constexpr uint32_t gate_source = 1u << 6, gate_fraction = 1u << 7, gate_mclk = 1u << 8, gate_bus = 1u << 12;
constexpr uint32_t gate_dmac2 = 1u << 7;                       /* of gate 10, [R1] p. 119 */
constexpr uint32_t reset_mclk = 1u << 8, reset_bus = 1u << 12; /* of reset 62, 1 is reset: [R1] p. 196 */

/* I2S5 */
constexpr uint32_t txcr = 0x00;     /* [R1] pp. 1526-1528 */
constexpr uint32_t ckr = 0x08;      /* [R1] pp. 1531-1533 */
constexpr uint32_t txfifolr = 0x0c; /* [R1] p. 1533 */
constexpr uint32_t dmacr = 0x10;    /* [R1] pp. 1533-1534 */
constexpr uint32_t intcr = 0x14;    /* [R1] pp. 1534-1535 */
constexpr uint32_t intsr = 0x18;    /* [R1] p. 1535 */
constexpr uint32_t xfer = 0x1c;     /* [R1] pp. 1535-1536 */
constexpr uint32_t clr = 0x20;      /* [R1] p. 1536 */
constexpr uint32_t clkdiv = 0x38;   /* [R1] p. 1541 */

constexpr uint32_t gpll_hz = 1188000000; /* [M], and what `prepare` insists on */
constexpr uint32_t source_divider = 6;   /* the value after reset: [R1] p. 102, bits 9:5 */

/* The transmitter gets 128 clocks a frame [M]. The only clock of I2S5 that the manual leads there is SCLK ([R1] p. 1548, table
 * 22-9), so SCLK is it. MCLK is made the same, so that it is right too if the transmitter should look at that one: Q4. */
constexpr uint32_t clocks_per_frame = 128;
constexpr uint32_t sclk_field = clocks_per_frame - 1; /* SCLK = ((field >> 1) + 1) * 2 * LRCK, [R1] p. 1533 */
static_assert(((sclk_field >> 1) + 1) * 2 == clocks_per_frame);
static_assert(clocks_per_frame >= 32 && clocks_per_frame <= 256); /* what I2S5 can do, [R1] p. 1512 */

/* It asks when this many words or fewer are left. 16 of 32 ([R1] p. 1511) are free then: just what a burst brings. */
constexpr uint32_t request_level = 16;

constexpr uint32_t transmit = 1u << 0;       /* of XFER, [R1] p. 1536 */
constexpr uint32_t clear_transmit = 1u << 0; /* of CLR; goes back to 0 by itself, [R1] p. 1536 */
constexpr uint32_t dma_enable = 1u << 8;     /* of DMACR, [R1] p. 1534 */
constexpr uint32_t underrun = 1u << 1;       /* of INTSR, [R1] p. 1535 */
constexpr uint32_t underrun_enable = 1u << 1, underrun_clear = 1u << 2; /* of INTCR, [R1] p. 1535 */

/* The upper half says which of the lower bits a write changes: [R1] p. 119, 158, 196 */
constexpr uint32_t only(uint32_t bits, uint32_t value) {
    return bits << 16 | (value & bits);
}

constexpr bool known_rate(uint32_t hz) {
    return hz == 32000 || hz == 44100 || hz == 48000;
}

struct Fraction {
    uint32_t numerator, denominator;
};

/* The fraction of the divided GPLL that gives this clock, with nothing left over */
constexpr Fraction fraction_for(uint32_t rate_hz) {
    const uint32_t wanted = rate_hz * clocks_per_frame, source = gpll_hz / source_divider;
    uint32_t a = source, b = wanted;
    while (b) {
        const uint32_t rest = a % b;
        a = b;
        b = rest;
    }
    return {wanted / a, source / a};
}
/* Both fit into 16 bits ([R1] p. 30), and the lower one is at least 20 times the upper one ([R1] p. 360) */
constexpr bool usable(Fraction f) {
    return f.numerator && f.numerator <= 0xffff && f.denominator <= 0xffff &&
           f.denominator >= 20 * f.numerator;
}
static_assert(gpll_hz % source_divider == 0);
static_assert(usable(fraction_for(32000)) && usable(fraction_for(44100)) && usable(fraction_for(48000)));

/* FOUT = (m + k / 65536) * 24 MHz / (p * 2^s): [R1] p. 359; the 24 MHz: p. 30; the fields: pp. 56-57 */
template <class Registers> bool gpll_is_as_expected(Registers &cru) noexcept {
    const uint32_t con0 = cru.rd32(gpll_con0), con1 = cru.rd32(gpll_con1), con2 = cru.rd32(gpll_con2);
    if (con0 >> 15 & 1) /* bypass: the 24 MHz themselves, [R1] p. 56 */
        return false;
    const uint32_t m = con0 & 0x3ff, p = con1 & 0x3f, s = con1 >> 6 & 7;
    if (p == 0 || s > 6 || (con2 & 0xffff) != 0) /* k would leave something over */
        return false;
    return uint64_t{m} * 24000000 == (uint64_t{gpll_hz} * p << s);
}

/* The logic empties itself, and with it the FIFO; done when the bit is 0 again: [R1] p. 1536, p. 1549 */
template <class Registers, class Env> bool clear(Registers &i2s, Env &env) noexcept {
    i2s.wr32(clr, clear_transmit);
    return env.wait(1000, [&i2s] { return (i2s.rd32(clr) & clear_transmit) == 0; });
}

/* The bit is called self-clearing in one summary and not in the other ([R1] pp. 1524, 1535): put it back ourselves */
template <class Registers> void forget_underrun(Registers &i2s) noexcept {
    i2s.wr32(intcr, underrun_enable | underrun_clear);
    i2s.wr32(intcr, underrun_enable);
}

} // namespace detail

/* Clock, reset and format of I2S5 for this rate, with requests to the DMA controller. It does not send yet. Null, or what is
 * wrong. */
template <class Registers, class Env>
const char *prepare(Registers &cru, Registers &i2s, uint32_t rate_hz, Env &env) noexcept {
    using namespace detail;
    if (!known_rate(rate_hz)) return "I2S5: only 32, 44.1 and 48 kHz";
    if (!gpll_is_as_expected(cru))
        return "I2S5: GPLL does not run at 1188 MHz, so the rate would not be exact";
    const Fraction fraction = fraction_for(rate_hz);

    /* Quiet first: the reset ends whatever is being sent. Then the clock's path is closed while it changes. */
    cru.wr32(reset_62, only(reset_mclk | reset_bus, reset_mclk | reset_bus)); /* [R1] p. 196 */
    cru.wr32(gate_62, only(gate_source | gate_fraction | gate_mclk,
                           gate_source | gate_fraction | gate_mclk)); /* [R1] p. 159 */

    cru.wr32(clksel_140, only(1u << 10 | 0x1fu << 5, 0u << 10 | (source_divider - 1)
                                                                    << 5)); /* GPLL, divided: [R1] p. 102 */
    cru.wr32(clksel_141,
             fraction.numerator << 16 | fraction.denominator); /* no mask in this register: [R1] p. 102 */
    cru.wr32(clksel_142, only(3, 1));                          /* MCLK is the fraction: [R1] p. 102 */

    cru.wr32(gate_62,
             only(gate_source | gate_fraction | gate_mclk | gate_bus, 0)); /* 0 is on: [R1] pp. 158-159 */
    cru.wr32(gate_10, only(gate_dmac2, 0));                                /* [R1] p. 119 */
    env.delay(10); /* the manual gives no time; these are 40 periods of the slowest MCLK: Q5 */
    cru.wr32(reset_62, only(reset_mclk | reset_bus, 0)); /* [R1] p. 196 */
    env.delay(10);

    /* The order of [R1] p. 1549, fig. 22-20 */
    i2s.wr32(xfer, 0);
    if (!clear(i2s, env)) return "I2S5: its logic does not clear, perhaps it has no clock";
    i2s.wr32(txcr, 3u << 29 | 2u << 27 | 1u << 25 |
                       0u << 23   /* each output has its own path, as after reset: [R1] pp. 1526-1527 */
                       | 0u << 15 /* two channels: [R1] p. 1527 */
                       | 1u << 12 /* the sample is in the upper bits of the word: [R1] p. 1527 */
                       | 0u << 11 /* the highest bit goes first: [R1] p. 1528 */
                       | 0u << 9  /* I2S normal, [R1] p. 1528, fig. 22-5 p. 1514: Q6 */
                       | 0u << 5  /* I2S format: [R1] p. 1528 */
                       | (24 - 1) << 0); /* 24 bits: [R1] p. 1528 */
    i2s.wr32(ckr,
             1u << 28       /* "Please set it to 2'b01 in all situations": [R1] p. 1531 */
                 | 0u << 27 /* master, the only thing I2S5 can be: [R1] pp. 1511, 1531, 1547 */
                 | 0u << 26 /* data changes at the falling edge: [R1] p. 1531 */
                 | 0u << 24 /* low is left: [R1] p. 1532 */
                 |
                 sclk_field << 8 /* the receiving half has nothing to do, and the same value: [R1] p. 1532 */
                 | sclk_field << 0); /* [R1] p. 1533 */
    i2s.wr32(clkdiv, 1 - 1);         /* SCLK = MCLK / 1: [R1] p. 1541. Q4 */
    i2s.wr32(intcr,
             underrun_enable); /* so that INTSR shows it; nobody listens to the interrupt: [R1] p. 1535. Q7 */
    i2s.wr32(dmacr, dma_enable | request_level); /* [R1] p. 1534 */
    return nullptr;
}

/* It sends from now on. The DMA channel runs already and has filled the FIFO. */
template <class Registers> void run(Registers &i2s) noexcept {
    detail::forget_underrun(i2s);
    i2s.wr32(detail::xfer, detail::transmit); /* [R1] pp. 1536, 1549 */
}

/* It sends nothing, and asks for nothing. I2S5 must have its clocks, so not before the first `prepare`. */
template <class Registers, class Env> bool stop(Registers &i2s, Env &env) noexcept {
    using namespace detail;
    i2s.wr32(dmacr, request_level); /* no more requests: [R1] p. 1534 */
    if (i2s.rd32(xfer) & transmit) {
        const bool real_underrun = i2s.rd32(intsr) & underrun;
        /* "XFER can not be disabled until the current transfer has completed", [R1] p. 1549: let the FIFO run empty. That
         * is at most 32 words and a burst on its way, 24 frames, 750 us at 32 kHz. Then the last frame. Q8 */
        env.wait(2000, [&i2s] { return (i2s.rd32(txfifolr) & 0x3f) == 0; }); /* [R1] p. 1533 */
        env.delay(64);
        i2s.wr32(xfer, 0); /* also if it did not run empty: nothing shall be sent any more */
        if (!real_underrun) forget_underrun(i2s); /* that one was ours */
    }
    const bool cleared = clear(i2s, env);
    return cleared && (i2s.rd32(xfer) & transmit) == 0 && (i2s.rd32(dmacr) & dma_enable) == 0;
}

/* The FIFO was empty since the last call */
template <class Registers> bool take_underrun(Registers &i2s) noexcept {
    if ((i2s.rd32(detail::intsr) & detail::underrun) == 0) /* [R1] p. 1535 */
        return false;
    detail::forget_underrun(i2s);
    return true;
}

} // namespace malum::i2s_out
