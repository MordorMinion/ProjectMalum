/* See flagm_veneers.hpp. */

#include "flagm_veneers.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace malum::flagm_veneers {
namespace {

constexpr int kReadWrite = 3, kReadExecute = 5; /* mach/vm_prot.h */
constexpr int kFixed = 0;                       /* mach/vm_statistics.h: at this address or not at all */

/* The last programs with a pool. The memory is the program's and goes with it, so an entry can be of one that has ended. */
struct Pool {
    void *map;
    uint64_t base; /* if full from the start: where no room was */
    int32_t pid;
    uint32_t used;
};
IOLock *g_lock;
uint64_t g_secret; /* another one after each start */

/* How often programs without a pool have asked */
struct Count {
    void *map;
    int32_t pid;
    uint32_t times;
};
/* not in the kext's own data, which has no room */
struct Tables {
    Pool pools[32];
    Count counts[16];
    uint32_t next_pool, next_count;
};
Tables *g_tables;

/* Is it still there? A program may have unmapped it, and another may have its map and number. The first slot is never used. */
bool alive(const Pool &pool) noexcept {
    uint64_t head = 0u;
    return kpi_copyin(pool.base, &head, sizeof(head)) == 0 && head == mark(g_secret, pool.base);
}

/* Is the memory at pc the program's own? One reference to it means one mapping, and no file: a file's memory has a second one. The
 * caller has seen that the program can write there, so it is not a copy that is still to be made. */
bool private_memory(void *map, uint64_t pc) noexcept {
    constexpr int kTopInfo = 12; /* mach/vm_region.h */
    struct {
        uint32_t object, references, private_pages, shared_pages;
        uint8_t share_mode;
    } info{};
    uint64_t at = pc, size = 0u;
    uint32_t words = sizeof(info) / sizeof(uint32_t);
    void *name = nullptr;
    return kpi_mach_vm_region(map, &at, &size, kTopInfo, &info, &words, &name) == 0 && at <= pc &&
           info.references == 1u;
}

bool often(void *map, int32_t pid) noexcept {
    for (Count &count : g_tables->counts)
        if (count.map == map && count.pid == pid) return ++count.times > kBefore;
    g_tables->counts[g_tables->next_count++ % 16u] = {map, pid, 1u};
    return false;
}

/* Written once and then executed only, as macOS allows it for a program that may not have both. The shim writes to it through
 * the kernel's own mapping, of which the pager does not know: so it is wired. */
bool make(void *map, uint64_t base) noexcept {
    uint64_t at = base;
    if (kpi_mach_vm_allocate(map, &at, kPoolBytes, kFixed) != 0) return false;
    bool marked = true;
    for (uint64_t marks[32]; marked && at < base + kPoolBytes; at += sizeof(marks)) {
        for (uint64_t i = 0u; i < 32u; ++i)
            marks[i] = mark(g_secret, at + 8u * i);
        marked = kpi_copyout(marks, at, sizeof(marks)) == 0;
    }
    if (marked && kpi_vm_map_wire(map, base, base + kPoolBytes, kReadWrite, 1) == 0 &&
        kpi_mach_vm_protect(map, base, kPoolBytes, 0, kReadExecute) == 0)
        return true;
    (void)kpi_mach_vm_deallocate(map, base, kPoolBytes);
    return false;
}

uint64_t slot_locked(uint64_t pc) noexcept {
    void *const map = kpi_get_task_map(kpi_current_task());
    const int32_t pid = kpi_proc_selfpid();
    if (!map || !private_memory(map, pc)) return 0u;
    for (Pool &pool : g_tables->pools) {
        if (pool.map != map || pool.pid != pid || !in_reach(pc, pool.base)) continue;
        if (pool.used == kSlots) {
            if (pool.base & (kStep - 1u)) return 0u; /* none was found here before */
            continue;
        }
        if (alive(pool)) return pool.base + kSlotBytes * pool.used++;
        pool = {};
    }
    if (!often(map, pid)) return kLater;
    Pool &pool = g_tables->pools[g_tables->next_pool++ % 32u];
    pool = {map, (pc & ~(kStep - 1u)) | 4u, pid, kSlots};
    for (uint32_t step = 0u; step < kSteps; ++step) {
        const uint64_t base = candidate(pc, step);
        if (!base || !in_reach(pc, base) || !make(map, base)) continue;
        klog("[malum:flagm] program %d: %u veneers from 0x%llx for code at 0x%llx\n", pid, kSlots - 1u,
             static_cast<unsigned long long>(base), static_cast<unsigned long long>(pc));
        pool.base = base;
        pool.used = 2u; /* slot 0 stays as it is, for alive() */
        return base + kSlotBytes;
    }
    klog("[malum:flagm] program %d: no room for veneers near 0x%llx\n", pid,
         static_cast<unsigned long long>(pc));
    return 0u;
}

} // namespace

uint64_t slot(uint64_t pc, uint32_t w, uint64_t code[FV_WORDS]) noexcept {
    uint32_t veneer[FV_WORDS] = {};
    if (flagm_veneer(veneer, w, pc, pc + 64u) == 0u) return 0u;
    const bool interrupts = kpi_ml_set_interrupts_enabled(true);
    kpi_IOLockLock(g_lock);
    const uint64_t at = slot_locked(pc);
    kpi_IOLockUnlock(g_lock);
    (void)kpi_ml_set_interrupts_enabled(interrupts);
    if (at <= kLater) return at;
    const uint32_t words = flagm_veneer(veneer, w, pc, at);
    for (uint32_t i = words; i < FV_WORDS; ++i)
        veneer[i] = 0u; /* undefined */
    for (uint32_t i = 0u; i < FV_WORDS / 2u; ++i) {
        code[i] = static_cast<uint64_t>(veneer[2u * i + 1u]) << 32 | veneer[2u * i];
        code[FV_WORDS / 2u + i] = mark(g_secret, at + 8u * i);
    }
    return words != 0u ? at : 0u;
}

bool start() noexcept {
    uint64_t now = 0u;
    kpi_clock_get_uptime(&now);
    kpi_read_random(&g_secret, sizeof(g_secret));
    g_secret ^= now;
    g_tables = static_cast<Tables *>(kpi_IOMallocData(sizeof(Tables)));
    if (g_tables) kpi_bzero(g_tables, sizeof(Tables));
    g_lock = kpi_IOLockAlloc();
    return g_tables && g_lock;
}

} // namespace malum::flagm_veneers
