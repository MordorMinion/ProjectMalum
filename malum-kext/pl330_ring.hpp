// SPDX-License-Identifier: MIT
#pragma once
/* A program for Arm's PL330 DMA controller (DDI 0424) that feeds a peripheral's FIFO from a ring in memory without end, or
 * the ring from the FIFO,
 * and the few numbers of Rockchip's clocks that go with it. Pure code, tested by tests/pl330_ring_driver.cpp.
 * Written with Linux' pl330.c and clk-pll.c at hand (GPL-2.0), not compared with the manual yet (docs/rk3588/licensing.md). */

#include <stdint.h>

namespace malum::pl330 {

constexpr uint32_t kDebugStatus = 0xd00u, kDebugCommand = 0xd04u, kDebugInst0 = 0xd08u, kDebugInst1 = 0xd0cu;
constexpr uint32_t channel_fault(uint32_t n) noexcept {
    return 0x040u + 4u * n;
}
constexpr uint32_t channel_status(uint32_t n) noexcept {
    return 0x100u + 8u * n;
}
constexpr uint32_t channel_pc(uint32_t n) noexcept {
    return 0x104u + 8u * n;
}
constexpr uint32_t channel_source(uint32_t n) noexcept {
    return 0x400u + 0x20u * n;
}
constexpr uint32_t channel_destination(uint32_t n) noexcept {
    return 0x404u + 0x20u * n;
}
constexpr uint32_t kStopped = 0x0u,
                   kFaultCompleting = 0xeu; /* bits 3:0 of a channel's status; 0xf: faulting */

/* What the debug registers take to have the controller execute an instruction at once. */
struct Debug {
    uint32_t inst0, inst1;
};
constexpr Debug kill(uint32_t channel) noexcept {
    return {0x01u << 16 | channel << 8 | 1u, 0u}; /* DMAKILL, by the channel itself */
}
constexpr Debug go(uint32_t channel, uint32_t program) noexcept {
    return {channel << 24 | 0xa2u << 16, program}; /* DMAGO for a non-secure channel, by the manager */
}

constexpr uint32_t kBurstBytes = 32u; /* 8 words of 4 bytes */

struct Program {
    uint8_t bytes[96];
    uint32_t size;
    bool receive;

    constexpr void put(uint32_t a) noexcept {
        if (size < sizeof(bytes)) bytes[size] = static_cast<uint8_t>(a);
        ++size;
    }
    constexpr void put(uint32_t a, uint32_t b) noexcept {
        put(a);
        put(b);
    }
    constexpr void move(uint32_t reg, uint32_t value) noexcept { /* DMAMOV */
        put(0xbcu, reg);
        for (uint32_t i = 0; i < 4u; ++i)
            put(value >> (8u * i));
    }
    /* `count` bursts: wait for the peripheral, load, store. */
    constexpr void inner(uint32_t count, uint32_t request) noexcept {
        put(0x22u, count - 1u); /* DMALP, counter 1 */
        const uint32_t top = size;
        put(0x32u, request << 3); /* DMAWFP burst */
        if (receive) {
            put(0x27u, request << 3); /* DMALDP burst */
            put(0x08u);               /* DMAST */
        } else {
            put(0x04u);               /* DMALD */
            put(0x2bu, request << 3); /* DMASTP burst */
        }
        put(0x3cu, size - top); /* DMALPEND, counter 1 */
    }
    constexpr void bursts(uint32_t count, uint32_t request) noexcept {
        if (const uint32_t rounds = count / 256u) {
            put(0x20u, rounds - 1u); /* DMALP, counter 0 */
            const uint32_t top = size;
            inner(256u, request);
            put(0x38u, size - top); /* DMALPEND, counter 0 */
        }
        if (count % 256u) inner(count % 256u, request);
    }
};

/* Starts at byte `start` of the ring, and goes round from there. Sizes in whole bursts, the ring at most 2 MiB. */
constexpr bool ring_program(Program &p, uint32_t ring, uint32_t ring_bytes, uint32_t start, uint32_t fifo,
                            uint32_t request, bool receive = false) noexcept {
    p = {};
    p.receive = receive;
    if (ring_bytes == 0u || ring_bytes % kBurstBytes || ring_bytes / kBurstBytes > 65536u ||
        start >= ring_bytes || start % kBurstBytes || request > 31u)
        return false;
    constexpr uint32_t kControl = 1u;
    const uint32_t memory =
        receive ? 2u : 0u; /* the destination or the source, which counts up; the other is the FIFO */
    /* 8 beats of 4 bytes on either side, non-secure */
    p.move(kControl,
           (receive ? 1u << 14 : 1u) | 2u << 1 | 7u << 4 | 1u << 9 | 2u << 15 | 7u << 18 | 1u << 23);
    p.move(2u - memory, fifo);
    p.put(0x35u, request << 3); /* DMAFLUSHP */
    if (start != 0u) {
        p.move(memory, ring + start);
        p.bursts((ring_bytes - start) / kBurstBytes, request);
    }
    const uint32_t top = p.size;
    p.move(memory, ring);
    p.bursts(ring_bytes / kBurstBytes, request);
    p.put(0x2cu, p.size - top); /* DMALPEND of a loop without a count: written with counter 1 */
    return p.size <= sizeof(p.bytes);
}

/* A Rockchip PLL's output from its first three registers, with the 24 MHz crystal. */
constexpr uint32_t rockchip_pll_hz(uint32_t con0, uint32_t con1, uint32_t con2) noexcept {
    const uint32_t m = con0 & 0x3ffu, p = con1 & 0x3fu, s = con1 >> 6 & 7u;
    if (m == 0u || p == 0u) return 0u;
    const int64_t scaled =
        (static_cast<int64_t>(m) << 16) + static_cast<int16_t>(con2 & 0xffffu); /* m + k / 65536 */
    return static_cast<uint32_t>((24000000 * scaled / (static_cast<int64_t>(p) << s)) >> 16);
}

/* want = clock * m / n exactly, in the 16 bits the divider has for each, and slow enough for it (n >= 20 m). */
constexpr bool fraction(uint32_t want, uint32_t clock, uint32_t &m, uint32_t &n) noexcept {
    if (want == 0u || clock == 0u) return false;
    uint32_t a = clock, b = want;
    while (b != 0u) {
        const uint32_t r = a % b;
        a = b;
        b = r;
    }
    m = want / a;
    n = clock / a;
    return m <= 0xffffu && n <= 0xffffu && n >= 20u * m;
}

} // namespace malum::pl330
