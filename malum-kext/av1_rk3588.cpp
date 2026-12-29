/* Power, clocks and resets: rk3588_picture_power.hpp, a clean-room version (docs/rk3588/clean-room/av1-and-2d-engine.md). Starting a job and its end: Rockchip's kernel,
 * mpp_av1dec.c (GPL-2.0+ or MIT, used under MIT). The IOMMU: VeriSilicon's hantro_mmu.c (MIT or GPL, used under MIT;
 * docs/rk3588/licensing.md). */

#include "av1_rk3588.hpp"
#include "irq_kernel.hpp"
#include "malum_platform.hpp"
#include "rk3588_env.hpp"
#include "rk3588_picture_power.hpp"
#include "vma2_kpi.hpp"

namespace malum::av1 {

namespace {

using platform::dsb_sy;

constexpr uint64_t kPmuPhys = 0xfd8d0000u, kCruPhys = 0xfd7c0000u, kPhys = 0xfdc70000u;
constexpr uint32_t kCoreMhz = 396u; /* for who asks: rk3588_picture_power.hpp sets it */

/* The core. Its second-level cache and its compressor, 0x10000 and 0x20000 from here on, stay as a reset leaves them. */
constexpr uint32_t kControl = 0x4u;
constexpr uint32_t kStart = 1u << 0, kRaised = 1u << 8, kDone = 1u << 12;
constexpr uint32_t kErrors = 0x7e000u; /* bus, buffer, stream, time */
constexpr uint32_t kCacheStatus[] = {0x10020u, 0x10204u, 0x10208u};
/* The IOMMU: VeriSilicon's words 6, 97, 107, 226, 227 and 228 */
constexpr uint32_t kMmu = 0x30000u, kMmuId = kMmu + 0x018u, kMmuFlush = kMmu + 0x184u,
                   kMmuSpace = kMmu + 0x1acu, kMmuOn = kMmu + 0x388u, kMmuList = kMmu + 0x38cu,
                   kMmuListUpper = kMmu + 0x390u;
constexpr uint32_t kMmuName = 0x4d4du; /* "MM" */
constexpr uint32_t kLongestUs = 500000u, kLongNapUs = 20000u;

MmioRegion g_regs{}, g_pmu{}, g_cru{};
volatile uint32_t *g_list = nullptr; /* the directories the IOMMU can choose from: only the first is used */
uint64_t g_list_pa = 0u;
DeviceInterrupt g_interrupt{};
IOService *g_line = nullptr;
bool g_started = false;
bool g_broken =
    false; /* a restart failed: the old job may still write, and only a restart may be tried again */
bool g_alive = false;  /* the core has power: the handler may touch it */
uint32_t g_ended = 0u; /* register 1 when the job ended, from the handler */

/* In interrupt context. The line is high until the register is written, which also takes the status away. */
void on_interrupt(OSObject *, void *, IOService *, int) noexcept {
    if (!__atomic_load_n(&g_alive, __ATOMIC_ACQUIRE)) return;
    const uint32_t status = g_regs.rd32(kControl);
    if ((status & kRaised) == 0u) return;
    g_regs.wr32(kControl, 0u);
    dsb_sy();
    __atomic_store_n(&g_ended, status, __ATOMIC_RELEASE);
    g_interrupt.signal();
}

/* Takes the interrupt away for as long as something else looks at the register, or while it has no power. */
class ScopedMask {
  public:
    ScopedMask() noexcept {
        if (g_line) (void)kpi_IOService_disableInterrupt(g_line, 0);
    }
    ~ScopedMask() noexcept {
        if (g_line) (void)kpi_IOService_enableInterrupt(g_line, 0);
    }
    ScopedMask(const ScopedMask &) = delete;
    ScopedMask &operator=(const ScopedMask &) = delete;
};

/* After a job that went wrong nothing of it may write any more, and the next has to work. */
bool restart() noexcept {
    const ScopedMask mask;
    __atomic_store_n(&g_alive, false, __ATOMIC_RELEASE);
    KernelEnv env;
    const char *what = av1_power::restart(g_pmu, g_cru, env);
    if (what) klog("[MALUM-AV1] no restart: %s\n", what);
    g_broken = what != nullptr;
    __atomic_store_n(&g_alive, !g_broken, __ATOMIC_RELEASE);
    return !g_broken;
}

/* From now on the core sees the memory of this directory and no other. */
void mmu_use(uint64_t directory) noexcept {
    volatile uint32_t *const list = g_list;
    if (list[0] != static_cast<uint32_t>(directory) || list[1] != static_cast<uint32_t>(directory >> 32) ||
        g_regs.rd32(kMmuOn) == 0u) {
        /* one for each of the two kinds of access that it tells apart */
        for (uint32_t i = 0u; i < 4u; i += 2u) {
            list[i] = static_cast<uint32_t>(directory);
            list[i + 1u] = static_cast<uint32_t>(directory >> 32);
        }
        dsb_sy();
        g_regs.wr32(kMmuList, static_cast<uint32_t>(g_list_pa));
        g_regs.wr32(kMmuListUpper, static_cast<uint32_t>(g_list_pa >> 32));
        g_regs.wr32(kMmuSpace, 1u << 16);
        g_regs.wr32(kMmuSpace, 0u);
        g_regs.wr32(kMmuOn, 1u);
    }
    g_regs.wr32(kMmuFlush, 0x10u);
    g_regs.wr32(kMmuFlush, 0u);
    dsb_sy();
}

/* Sleeps until the interrupt; looks for itself now and then, should nobody tell. */
bool finished(uint32_t &status) noexcept {
    const uint64_t began = now_usec();
    for (;;) {
        const uint32_t ticket = g_interrupt.ticket();
        if ((status = __atomic_load_n(&g_ended, __ATOMIC_ACQUIRE)) != 0u) return true;
        const bool late = now_usec() - began > kLongestUs;
        if (!late && g_interrupt.sleep(ticket, g_line ? kLongNapUs : 200u)) continue;
        const ScopedMask mask;
        if ((status = __atomic_load_n(&g_ended, __ATOMIC_ACQUIRE)) != 0u) return true;
        status = g_regs.rd32(kControl);
        if ((status & kRaised) != 0u) {
            g_regs.wr32(kControl, 0u);
            return true;
        }
        if (late) return false;
    }
}

} // namespace

bool start(volatile uint32_t *list, uint64_t list_pa) noexcept {
    if (g_started) return g_alive;
    g_started = true;
    g_list = list;
    g_list_pa = list_pa;
    if (!g_regs.map(kPhys, 0x40000u) || !g_pmu.map(kPmuPhys, 0x10000u) || !g_cru.map(kCruPhys, 0x1000u))
        return false;
    KernelEnv env;
    if (const char *what = av1_power::on(g_pmu, g_cru, env)) {
        klog("[MALUM-AV1] off: %s\n", what);
        return false;
    }
    if (!restart()) return false; /* whatever the boot loader has left in it */
    const uint32_t mmu = g_regs.rd32(kMmuId);
    if (mmu >> 16 != kMmuName) { /* without it, a program could reach all of the memory */
        klog("[MALUM-AV1] an unknown IOMMU: 0x%x\n", mmu);
        __atomic_store_n(&g_alive, false, __ATOMIC_RELEASE);
        return false;
    }
    if (g_interrupt.enable()) g_line = take_interrupt("/arm-io/malum-av1", 0, on_interrupt, nullptr);
    klog("[MALUM-AV1] on, hardware 0x%x, IOMMU 0x%x, %s\n", g_regs.rd32(0u), mmu,
         g_line ? "with an interrupt" : "without an interrupt");
    return true;
}

bool quiet() noexcept {
    return !g_broken || restart();
}

uint32_t hardware() noexcept {
    return g_alive ? g_regs.rd32(0u) : 0u;
}
uint32_t mhz() noexcept {
    return kCoreMhz;
}

bool run(uint64_t directory, const uint32_t *registers, uint32_t count, uint32_t &status) noexcept {
    status = 0u;
    if (!g_alive && !(g_broken && restart())) return false;
    mmu_use(directory);
    for (uint32_t i = 2u; i < count; ++i)
        g_regs.wr32(i * 4u, registers[i]);
    __atomic_store_n(&g_ended, 0u, __ATOMIC_RELEASE);
    dsb_sy();
    g_regs.wr32(kControl, kStart);
    const bool done = finished(status);
    if (done && (status & kDone) != 0u && (status & kErrors) == 0u) {
        for (uint32_t at : kCacheStatus)
            g_regs.wr32(at, 0u);
        return true;
    }
    static uint32_t told;
    if (told < 40u) {
        ++told;
        klog("[MALUM-AV1] a job %s: status 0x%x\n", done ? "failed" : "did not end", status);
    }
    (void)restart();
    return done; /* the status tells of errors in the stream */
}

} // namespace malum::av1
