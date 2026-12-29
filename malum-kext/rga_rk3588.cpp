/* Registers, those of power, clock and reset too: Rockchip's manual (RK3588 TRM V1.0, Part 2, chapter 5, and Part 1, CRU and PMU). The order of
 * steps for power and reset follows an older version of vdec_rk3588.cpp, which had it from GPL drivers, and is to be written anew
 * (docs/rk3588/clean-room/av1-and-2d-engine.md). */

#include "rga_rk3588.hpp"
#include "irq_kernel.hpp"
#include "malum_platform.hpp"
#include "rk3588_env.hpp"
#include "rk3588_iommu.hpp"
#include "vma2_kpi.hpp"

namespace malum::rga {

namespace {

using platform::wait_us_until;

constexpr uint64_t kPmuPhys = 0xfd8d8000u, kCruPhys = 0xfd7c0000u, kPhys = 0xfdb60000u;
/* PD_RGA30 lies inside of PD_VDPU, whose bus it shares. The upper half-word enables the write. */
constexpr uint32_t kPmuGate = 0x14cu, kPmuUp = 0x290u, kGateBit = 1u << 11, kUpBit = 1u << 10;
constexpr uint32_t kSel100 = 0x490u, kGate45 = 0x8b4u, kReset45 = 0xab4u;
constexpr uint32_t kClocks = 7u << 10; /* the bus interfaces and the core */
constexpr uint32_t kCoreClock =
    0xff00u << 16 | 1u << 13 | 1u << 8; /* CPLL / 2 = 750 MHz, which it has after a reset, too */

constexpr uint32_t kControl = 0x000u, kVersion = 0x018u, kEvents = 0x020u, kRaised = 0x024u, kClear = 0x02cu;
constexpr uint32_t kDone = 1u << 0, kMmuEvent = 1u << 1, kBusError = 1u << 2,
                   kAll = kDone | kMmuEvent | kBusError;
constexpr uint32_t kIn = 0x100u, kInLuma = 0x110u, kInChroma = 0x114u, kInStride = 0x11cu, kInSize = 0x124u,
                   kInOffset = 0x128u, kInPart = 0x12cu, kInShown = 0x130u, kInScale = 0x134u,
                   kInChromaStride = 0x138u;
constexpr uint32_t kSecondIn = 0x140u, kOverlap = 0x180u, kOverlapOffset = 0x184u;
constexpr uint32_t kOut = 0x1a0u, kOutStride = 0x1a8u, kOutChromaStride = 0x1acu, kOutLuma = 0x1b0u,
                   kOutChroma = 0x1b4u;
constexpr uint32_t kTenBits420 = 2u << 4, kTwoPlanes = 1u << 8, kCompact = 1u << 10;
/* The manual's "big-endian" for pictures that are not compact. Measured: the ten bits are at the top of the 16 then, in the
 * processor's byte order, and at the bottom without it. */
constexpr uint32_t kAtTheTop = 1u << 11;
constexpr uint32_t kInOn = 1u << 0, kNoScaling = 1u << 20 | 1u << 22;
constexpr uint32_t kOutstanding = 31u << 13; /* writes on their way */
constexpr uint32_t kYuv = 1u << 2;           /* of kOverlap */
constexpr uint32_t kMmu = 0xf00u;
constexpr uint32_t kLongestUs = 200000u;

MmioRegion g_regs{}, g_pmu{}, g_cru{};
DeviceInterrupt g_interrupt{};
bool g_started = false;
bool g_alive = false; /* the core has power: the handler may touch it */

/* In interrupt context. The line is high until no event may raise it. What has happened stays in the register for unpack(): a handler
 * that comes late can then not end the next picture. */
void on_interrupt(OSObject *, void *, IOService *, int) noexcept {
    if (!__atomic_load_n(&g_alive, __ATOMIC_ACQUIRE)) return;
    g_regs.wr32(kEvents, 0u);
    platform::dsb_sy();
    g_interrupt.signal();
}

/* It must not write any more after a job that went wrong. */
void reset() noexcept {
    g_cru.wr32(kReset45, kClocks << 16 | kClocks);
    platform::dsb_sy();
    udelay(20u);
    g_cru.wr32(kReset45, kClocks << 16);
    platform::dsb_sy();
    udelay(20u);
}

} // namespace

bool start() noexcept {
    if (g_started) return g_alive;
    g_started = true;
    if (!g_regs.map(kPhys, 0x1000u) || !g_pmu.map(kPmuPhys, 0x400u) || !g_cru.map(kCruPhys, 0x1000u))
        return false;
    g_cru.wr32(kSel100, kCoreClock);
    g_cru.wr32(kGate45, kClocks << 16);
    if ((g_pmu.rd32(kPmuUp) & kUpBit) == 0u) g_pmu.wr32(kPmuGate, kGateBit << 16);
    if (!wait_us_until(10000u, 10u, [] { return (g_pmu.rd32(kPmuUp) & kUpBit) != 0u; })) {
        klog("[MALUM-RGA] no power: gates 0x%x, up 0x%x\n", g_pmu.rd32(kPmuGate), g_pmu.rd32(kPmuUp));
        return false;
    }
    reset();
    g_regs.wr32(kEvents, 0u);
    g_regs.wr32(kClear, ~0u);
    __atomic_store_n(&g_alive, true, __ATOMIC_RELEASE);
    const bool line = g_interrupt.enable() && take_interrupt("/arm-io/malum-rga", 0, on_interrupt, nullptr);
    klog("[MALUM-RGA] on, version 0x%x, %s\n", g_regs.rd32(kVersion),
         line ? "with an interrupt" : "without an interrupt");
    return true;
}

bool unpack(uint64_t directory, const Picture &from, const Picture &to, uint32_t width,
            uint32_t height) noexcept {
    if (!g_alive || !possible(from, to, width, height)) return false;
    KernelEnv env;
    if (!iommu::start(g_regs, kMmu, directory, env)) {
        klog("[MALUM-RGA] the IOMMU does not answer: 0x%x\n", g_regs.rd32(kMmu + iommu::reg::status));
        reset();
        return false;
    }
    const uint32_t size = height << 16 | width;
    g_regs.wr32(kIn, kInOn | kNoScaling | kTenBits420 | kTwoPlanes | kCompact);
    g_regs.wr32(kInLuma, from.luma);
    g_regs.wr32(kInChroma, from.chroma);
    g_regs.wr32(kInStride, from.stride / 4u); /* words of 32 bits */
    g_regs.wr32(kInChromaStride, from.stride / 4u);
    g_regs.wr32(kInSize, size);
    g_regs.wr32(kInOffset, 0u);
    g_regs.wr32(kInPart, size);
    g_regs.wr32(kInShown, size);
    g_regs.wr32(kInScale, 0u);
    g_regs.wr32(kSecondIn, 0u);
    g_regs.wr32(kOverlap, kYuv);
    g_regs.wr32(kOverlapOffset, 0u);
    g_regs.wr32(kOut, kTenBits420 | kTwoPlanes | kAtTheTop | kOutstanding);
    g_regs.wr32(kOutStride, to.stride / 4u);
    g_regs.wr32(kOutChromaStride, to.stride / 4u);
    g_regs.wr32(kOutLuma, to.luma);
    g_regs.wr32(kOutChroma, to.chroma);
    g_regs.wr32(kClear, ~0u);
    g_regs.wr32(kEvents, kAll);
    platform::dsb_sy();
    const uint64_t began = now_usec();
    g_regs.wr32(kControl, 1u);

    uint32_t ended = 0u;
    for (;;) {
        const uint32_t ticket = g_interrupt.ticket();
        ended = g_regs.rd32(kRaised) & kAll;
        if (ended != 0u || now_usec() - began > kLongestUs) break;
        (void)g_interrupt.sleep(ticket, 5000u); /* and look again, should nobody tell */
    }
    g_regs.wr32(kEvents, 0u);
    g_regs.wr32(kClear, ~0u);
    if ((ended & kAll) == kDone) return true;
    static uint32_t told;
    if (told < 20u) {
        ++told;
        const iommu::Fault fault = iommu::take_fault(g_regs, kMmu);
        klog("[MALUM-RGA] a picture of %ux%u failed: events 0x%x, %s 0x%x\n", width, height, ended,
             fault.page  ? "no page at"
             : fault.bus ? "a bus error of the IOMMU"
                         : "IOMMU fine",
             fault.address);
    }
    reset();
    return false;
}

} // namespace malum::rga
