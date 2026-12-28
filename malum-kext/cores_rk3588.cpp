/* See cores_rk3588.hpp. */

#include "cores_rk3588.hpp"
#include "cores_policy.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace malum::cores {
namespace {

constexpr uint32_t kFast = 4u; /* the A76, CPUs 0 to 3 of the device tree */
constexpr uint32_t kMost = 8u;
constexpr int kProcessorCpuLoadInfo = 2; /* mach/processor_info.h */
constexpr uint32_t kCpuStateIdle = 2u;   /* mach/machine.h */

uint32_t g_count;
uint32_t g_idle[kMost]; /* ticks at the last look */

/* Idle ticks of `cpu` since the last look; a tick is 10 ms */
uint32_t idle_since(uint32_t cpu) noexcept {
    void *processor = kpi_cpu_to_processor(static_cast<int>(cpu)), *host = nullptr;
    int info[4] = {};
    uint32_t count = 4u;
    if (!processor || kpi_processor_info(processor, kProcessorCpuLoadInfo, &host, info, &count) != 0 ||
        count < 4u)
        return 0u;
    const uint32_t ticks = static_cast<uint32_t>(info[kCpuStateIdle]), since = ticks - g_idle[cpu];
    g_idle[cpu] = ticks;
    return since;
}

uint32_t
    g_seen; /* the last look: groups that waited in the foreground, and in the background in the upper half */

/* The scheduler's counts (gen_vma2_kpi.py), one for each of its buckets: fixed priority, foreground, user-initiated, default,
 * utility, background.
 *
 * Runs in an interrupt of a slow core, which has nothing to do then. The thread below cannot look by itself: with four busy
 * threads on the fast cores it takes the place of one, and finds that one waiting each time. It sleeps again when this counts. */
void look(void *seen) noexcept {
    constexpr uint32_t kUntilItSleepsUs = 150u;
    uint32_t count[6];
    udelay(kUntilItSleepsUs);
    for (uint32_t i = 0; i < 6u; ++i)
        count[i] = __atomic_load_n(&kpi_sched_waiting[i], __ATOMIC_RELAXED);
    const uint32_t foreground = count[0] + count[1] + count[2] + count[3], background = count[4] + count[5];
    __atomic_store_n(static_cast<uint32_t *>(seen), foreground | background << 16, __ATOMIC_RELAXED);
}

void recommend(bool slow) noexcept {
    kpi_sched_perfcontrol_update_recommended_cores((1u << (slow ? g_count : kFast)) - 1u);
}

void watch(void *) noexcept {
    Policy policy{};
    Waiting waiting{};
    bool told = false;
    uint64_t last = now_usec();
    for (;;) {
        __atomic_store_n(&g_seen, 0u, __ATOMIC_RELAXED);
        if (!policy.slow) (void)kpi_cpu_xcall(static_cast<int>(g_count - 1u), look, &g_seen);
        kpi_IOSleep(kPeriodMs);
        const uint32_t seen = __atomic_load_n(&g_seen, __ATOMIC_RELAXED);
        const uint64_t now = now_usec(), spent = now - last;
        last = now;
        uint32_t fast = 0u, slow = 0u;
        for (uint32_t cpu = 0; cpu < g_count; ++cpu)
            (cpu < kFast ? fast : slow) += idle_since(cpu);
        if (spent == 0u) continue;
        const auto permille = [spent](uint32_t ticks) noexcept {
            return static_cast<uint32_t>(ticks * 10000000ull / spent);
        };
        const bool before = policy.slow;
        const bool enough = waiting.step(seen & 0xffffu, seen >> 16);
        if (policy.step(kFast, permille(fast), g_count - kFast, permille(slow), enough) == before) continue;
        recommend(policy.slow);
        if (!told) klog("[MALUM-CORES] the fast cores are busy: %u slow ones help\n", g_count - kFast);
        told = true;
    }
}

} // namespace

void start() noexcept {
    g_count = static_cast<uint32_t>(kpi_ml_get_cpu_count());
    if (g_count <= kFast || g_count > kMost) return;
    int mode = 1;
    (void)kpi_PE_parse_boot_argn("malum_slow_cores", &mode, sizeof(mode));
    klog("[MALUM-CORES] %u fast cores, %u slow ones: %s\n", kFast, g_count - kFast,
         mode == 0   ? "off"
         : mode == 2 ? "always on"
                     : "on while the fast ones are busy");
    if (mode == 2) return;
    recommend(false);
    if (mode != 0 && !kpi_IOCreateThread(watch, nullptr))
        klog("[MALUM-CORES] no thread: the slow ones stay off\n");
}

} // namespace malum::cores
