/* flagm_veneers.cpp: where the memory for veneers comes from, against a small model of the kernel's memory functions. */
#include "flagm_veneers.hpp"
#include "vma2_kpi.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

using namespace malum::flagm_veneers;

namespace {
int g_failed;
#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) std::printf("FAIL %d: %s\n", __LINE__, #x), g_failed = 1;                                  \
    } while (0)

struct Region {
    uint64_t size;
    int protection;
    bool wired;
    std::vector<uint8_t> bytes;
    uint32_t references = 1u;
};
struct Space {
    std::map<uint64_t, Region> regions;
};
Space g_spaces[40];
Space *g_now = &g_spaces[0];
int32_t g_pid = 100;
bool g_interrupts, g_wire_fails;
int g_locked, g_allocations;

Region *find(uint64_t at, uint64_t size) {
    for (auto &[base, r] : g_now->regions)
        if (at < base + r.size && base < at + size) return &r;
    return nullptr;
}
uint64_t g_now_base(uint64_t at) {
    for (auto &[base, r] : g_now->regions)
        if (at >= base && at < base + r.size) return base;
    return 0u;
}
bool is_slot(uint64_t at, uint64_t pc) {
    Region *r = find(at, kSlotBytes);
    const int64_t there = static_cast<int64_t>(at - pc),
                  back = static_cast<int64_t>(pc + 4u - (at + kSlotBytes));
    const auto near = [](int64_t d) { return d >= -0x8000000 && d < 0x8000000; };
    return r && r->protection == 5 && r->wired && at % kSlotBytes == 0u && near(there) && near(back);
}
/* for a CFINV */
uint64_t slot(uint64_t pc) {
    uint64_t code[FV_WORDS], there[FV_WORDS / 2u];
    uint64_t at = kLater;
    for (uint32_t i = 0u; at == kLater && i <= kBefore; ++i)
        at = malum::flagm_veneers::slot(pc, 0xd500401fu, code);
    if (at == 0u) return 0u;
    CHECK(at != kLater && code[2] >> 32 == fv_branch(at + 20u, pc + 4u) && code[3] == 0u);
    /* what the shim is to find there is there, and another number in every place */
    CHECK(kpi_copyin(at, there, sizeof(there)) == 0 && std::memcmp(there, code + 4, sizeof(there)) == 0);
    CHECK(there[0] != 0u && there[0] != there[1] && there[1] != there[2]);
    std::memcpy(find(at, 32u)->bytes.data() + (at - g_now_base(at)), code, 32u); /* as the shim does */
    return at;
}
} // namespace

extern "C" {
bool kpi_ml_set_interrupts_enabled(bool on) {
    const bool before = g_interrupts;
    g_interrupts = on;
    return before;
}
malum::IOLock *kpi_IOLockAlloc(void) {
    return reinterpret_cast<malum::IOLock *>(&g_locked);
}
void kpi_IOLockLock(malum::IOLock *) {
    CHECK(g_interrupts && g_locked == 0); /* it can sleep */
    ++g_locked;
}
void kpi_IOLockUnlock(malum::IOLock *) {
    --g_locked;
}
void *kpi_IOMallocData(size_t n) {
    return std::malloc(n);
}
void kpi_bzero(void *at, size_t n) {
    std::memset(at, 0, n);
}
void kpi_read_random(void *to, uint32_t n) {
    std::memset(to, 0x5a, n);
}
int kpi_mach_vm_region(void *, uint64_t *at, uint64_t *size, int flavor, void *info, uint32_t *count,
                       void **) {
    CHECK(flavor == 12 && *count == 5u);
    for (auto &[base, r] : g_now->regions)
        if (*at < base + r.size) { /* the region at or after the address */
            *at = base;
            *size = r.size;
            static_cast<uint32_t *>(info)[1] = r.references;
            return 0;
        }
    return 1;
}
void kpi_clock_get_uptime(uint64_t *t) {
    *t = 12345u;
}
malum::task_t kpi_current_task(void) {
    return reinterpret_cast<malum::task_t>(g_now);
}
void *kpi_get_task_map(malum::task_t task) {
    return reinterpret_cast<void *>(task);
}
int32_t kpi_proc_selfpid(void) {
    return g_pid;
}
int kpi_mach_vm_allocate(void *, uint64_t *at, uint64_t size, int flags) {
    CHECK(flags == 0 && *at % 16384u == 0u);
    if (find(*at, size)) return 3;
    ++g_allocations;
    g_now->regions[*at] = {size, 3, false, std::vector<uint8_t>(size), 1u};
    return 0;
}
int kpi_mach_vm_deallocate(void *, uint64_t at, uint64_t) {
    return g_now->regions.erase(at) ? 0 : 1;
}
int kpi_mach_vm_protect(void *, uint64_t at, uint64_t, int maximum, int protection) {
    CHECK(maximum == 0);
    g_now->regions.at(at).protection = protection;
    return 0;
}
int kpi_vm_map_wire(void *, uint64_t start, uint64_t, int access, int user) {
    CHECK(access == 3 && user == 1);
    if (g_wire_fails) return 5;
    g_now->regions.at(start).wired = true;
    return 0;
}
int kpi_copyout(const void *from, uint64_t at, size_t n) {
    Region *r = find(at, n);
    if (!r || !(r->protection & 2)) return 14;
    std::memcpy(r->bytes.data() + (at - g_now_base(at)), from, n);
    return 0;
}
int kpi_copyin(uint64_t at, void *to, size_t n) {
    Region *r = find(at, n);
    if (!r) return 14;
    std::memcpy(to, r->bytes.data() + (at - g_now_base(at)), n);
    return 0;
}
void malum_darwin_iolog_tramp(const char *, const uint64_t *, size_t) {}
}

int main() {
    const uint64_t code = 0x3ffc00000000ull, pc = code + 0x298788u;
    CHECK(start());
    uint64_t words[FV_WORDS];
    CHECK(malum::flagm_veneers::slot(pc, 0xd503201fu, words) == 0u && g_allocations == 0); /* a NOP */
    CHECK(slot(pc) == 0u && g_allocations == 0); /* no memory there */
    /* 4 GB of the program's own, as The Witcher 2 has: the place below it is the nearest */
    g_now->regions[code] = {uint64_t{1} << 32, 7, false, {}, 1u};
    /* mapped twice, by another program, or a file: none, however often it asks */
    g_now->regions.at(code).references = 2u;
    for (uint32_t i = 0u; i <= 2u * kBefore; ++i)
        CHECK(malum::flagm_veneers::slot(pc, 0xd500401fu, words) == 0u);
    g_now->regions.at(code).references = 1u;
    /* not before the program has done it often */
    for (uint32_t i = 0u; i < kBefore; ++i)
        CHECK(malum::flagm_veneers::slot(pc, 0xd500401fu, words) == kLater && g_allocations == 0);
    const uint64_t first = slot(pc);
    CHECK(is_slot(first, pc) && first == code - 0x100000u + kSlotBytes && !g_interrupts && !g_locked);
    CHECK(slot(pc + 4u) == first + kSlotBytes && g_allocations == 1);
    /* code out of its reach cannot have one: everything there is taken */
    CHECK(slot(code + 0x10000000u) == 0u && slot(code + 0x10000100u) == 0u && g_allocations == 1);
    CHECK(slot(pc) == first + 2u * kSlotBytes);
    /* a full pool: the next one */
    uint64_t last = 0u;
    for (uint32_t i = 3u; i < kSlots - 1u; ++i)
        CHECK(is_slot(last = slot(pc), pc));
    CHECK(last == first - kSlotBytes + kPoolBytes - kSlotBytes && g_allocations == 1);
    const uint64_t second = slot(pc);
    CHECK(is_slot(second, pc) && g_allocations == 2 && (second > last || second < first - kSlotBytes));
    /* unmapped by the program, or another program with the same map and number */
    g_now->regions.erase(second - kSlotBytes);
    CHECK(slot(pc) == second && g_allocations == 3);
    g_now->regions.at(second - kSlotBytes).bytes.assign(kPoolBytes, 0u); /* now it is someone else's */
    const uint64_t other = slot(pc);
    CHECK(is_slot(other, pc) && other != second + kSlotBytes && g_allocations == 4);
    /* no memory: nothing stays behind */
    g_now = &g_spaces[1];
    ++g_pid;
    g_wire_fails = true;
    g_now->regions[code] = {1u << 22, 7, false, {}, 1u};
    CHECK(slot(pc) == 0u && g_now->regions.size() == 1u);
    g_wire_fails = false;
    /* code at the lowest addresses */
    g_now = &g_spaces[2];
    ++g_pid;
    g_now->regions[0x4000u] = {0x4000u, 7, false, {}, 1u};
    CHECK(is_slot(slot(0x4000u), 0x4000u));
    /* more programs than entries: the first gets a new pool */
    for (int i = 3; i < 38; ++i) {
        g_now = &g_spaces[i];
        ++g_pid;
        g_now->regions[code] = {1u << 22, 7, false, {}, 1u};
        CHECK(is_slot(slot(pc), pc));
    }
    g_now = &g_spaces[2];
    g_pid = 102;
    CHECK(is_slot(slot(0x4000u), 0x4000u));
    /* the ends of a branch's reach */
    static_assert(in_reach(0x10000000u, 0x10000000u + kReach - kPoolBytes - 4u) &&
                  !in_reach(0x10000000u, 0x10000000u + kReach - kPoolBytes));
    static_assert(in_reach(0x10000000u, 0x10000000u - kReach + 8u) &&
                  !in_reach(0x10000000u, 0x10000000u - kReach + 4u));
    if (!g_failed) std::puts("ok");
    return g_failed;
}
