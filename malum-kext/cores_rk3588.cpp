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

/* The scheduler's counts of waiting threads (gen_vma2_kpi.py), one for each of its buckets: fixed priority, foreground,
 * default, utility, background. The last two are the services that macOS always has something to do for. One of
 * those may wait, as it did before; a queue of them, as after a start, is work for more cores. */
bool enough_wait() noexcept {
    uint32_t count[5];
    for (uint32_t i = 0; i < 5u; ++i)
        count[i] = __atomic_load_n(&kpi_sched_waiting[i], __ATOMIC_RELAXED);
    return count[0] + count[1] + count[2] != 0u || count[3] + count[4] >= 2u;
}

void recommend(bool slow) noexcept {
    kpi_sched_perfcontrol_update_recommended_cores((1u << (slow ? g_count : kFast)) - 1u);
}

void watch(void *) noexcept {
    Policy policy{};
    bool told = false;
    uint64_t last = now_usec();
    for (;;) {
        kpi_IOSleep(kPeriodMs);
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
        if (policy.step(kFast, permille(fast), g_count - kFast, permille(slow), enough_wait()) == before)
            continue;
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
