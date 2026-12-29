// SPDX-License-Identifier: MIT
#pragma once
/* For the headphone jack of the RK3588: a PL330 channel that goes round the ring, and an I2S controller that is the master of its
 * clocks. HDMI sound has rk3588_ring_dma.hpp and rk3588_i2s_out.hpp instead. Registers and the order of the steps come from Linux v6.18
 * (rockchip_i2s_tdm.h, pl330.c) and the PL330's manual. */

#include "malum_platform.hpp"
#include "pl330_ring.hpp"
#include "vma2_kpi.hpp"

namespace malum::i2s_out {

constexpr uint32_t kBytesPerFrame = 8u; /* two words of 32 bits */

struct DmaChannel {
    MmioRegion regs;
    uint32_t channel = 0u, request = 0u;
    bool receive = false, stuck = false;

    bool debug_idle() noexcept {
        for (uint32_t i = 0; i < 1000u; ++i) {
            if ((regs.rd32(pl330::kDebugStatus) & 1u) == 0u) return true;
            kpi_IODelay(1u);
        }
        return false;
    }
    /* Hands an instruction to the controller's manager thread or, for DMAKILL, to the channel. */
    bool execute(const pl330::Debug &d) noexcept {
        if (!debug_idle()) return false;
        regs.wr32(pl330::kDebugInst0, d.inst0);
        regs.wr32(pl330::kDebugInst1, d.inst1);
        regs.wr32(pl330::kDebugCommand, 0u);
        return debug_idle();
    }
    uint32_t status() noexcept { return regs.rd32(pl330::channel_status(channel)) & 0xfu; }
    uint32_t destination() noexcept { return regs.rd32(pl330::channel_destination(channel)); }
    uint32_t source() noexcept { return regs.rd32(pl330::channel_source(channel)); }
    bool halt() noexcept {
        if (status() != pl330::kStopped && execute(pl330::kill(channel)))
            for (uint32_t i = 0; i < 1000u && status() != pl330::kStopped; ++i)
                kpi_IODelay(1u);
        if (status() == pl330::kStopped) return true;
        stuck = true;
        klog("[MALUM-AUDIO] DMA request %u: channel %u does not stop (status 0x%x)\n", request, channel,
             status());
        return false;
    }
    /* Lets a stopped channel go at byte `start` of the ring. `code`: where the program is put, at `code_phys`. */
    bool start(uint32_t ring, uint32_t ring_bytes, uint32_t start, uint32_t fifo, uintptr_t code,
               uint32_t code_phys) noexcept {
        pl330::Program program{};
        if (!pl330::ring_program(program, ring, ring_bytes, start / pl330::kBurstBytes * pl330::kBurstBytes,
                                 fifo, request, receive))
            return false;
        auto *to = reinterpret_cast<volatile uint8_t *>(code);
        for (uint32_t i = 0; i < program.size; ++i)
            to[i] = program.bytes[i];
        platform::dsb_sy();
        return execute(pl330::go(channel, code_phys));
    }
};

constexpr uint32_t kRxcr = 0x04u, kRxdr = 0x28u,
                   kRxDma = 1u << 24 | 7u << 16; /* a request for each 8 words */
constexpr uint32_t kTxcr = 0x00u, kCkr = 0x08u, kFifoLevel = 0x0cu, kDmacr = 0x10u, kIntcr = 0x14u;
constexpr uint32_t kIntsr = 0x18u, kXfer = 0x1cu, kClr = 0x20u, kTxdr = 0x24u, kClkdiv = 0x38u;
constexpr uint32_t kTxcrFormat = 0x1fu | 3u << 15 | 3u << 9 | 3u << 5 | 1u << 14;
constexpr uint32_t kTxWatermark = 16u, kTxDma = 1u << 8, kUnderrunEnable = 1u << 1, kUnderrunClear = 1u << 2;
constexpr uint32_t kUnderrun = 1u << 1;

/* 32-bit words, I2S format, two channels, master, the transmitter's clocks for both directions. `mclk`: clocks per frame. */
inline void set_format(MmioRegion &i2s, uint32_t mclk) noexcept {
    constexpr uint32_t kBitsPerFrame = 64u, frame = kBitsPerFrame - 1u;
    const uint32_t div = mclk / kBitsPerFrame - 1u;
    i2s.wr32(kXfer, 0u);
    i2s.wr32(kClr, 3u);
    for (uint32_t i = 0; i < 100u && i2s.rd32(kClr) != 0u; ++i)
        kpi_IODelay(1u);
    i2s.wr32(kTxcr, (i2s.rd32(kTxcr) & ~kTxcrFormat) | 31u);
    i2s.wr32(kRxcr, (i2s.rd32(kRxcr) & ~kTxcrFormat) | 31u);
    i2s.wr32(kCkr, 1u << 28 | div << 16 | frame << 8 | frame);
    i2s.wr32(kClkdiv, div << 8 | div);
    i2s.wr32(kIntcr,
             kUnderrunEnable | kUnderrunClear); /* only to latch the flag: nobody takes the interrupt */
}

inline bool take_underrun(MmioRegion &i2s) noexcept {
    if ((i2s.rd32(kIntsr) & kUnderrun) == 0u) return false;
    i2s.wr32(kIntcr, kUnderrunEnable | kUnderrunClear);
    return true;
}

} // namespace malum::i2s_out
