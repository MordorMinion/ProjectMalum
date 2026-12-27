#include "mali_pool.hpp"
#include "vma2_kpi.hpp"

namespace malum::mali {

bool pool_init(Pool &pool, uint64_t base, uint64_t end, uint32_t pieces) noexcept {
    pool = {base, end, 0u, static_cast<Extent *>(kpi_IOMallocData(pieces * sizeof(Extent))), 0u, pieces};
    return pool.used != nullptr;
}

uint64_t pool_take(Pool &pool, uint64_t size, uint64_t align, uint32_t tag) noexcept {
    if (pool.count == pool.capacity || size == 0u || size > pool.end - pool.base) return 0u;
    const bool low = size >= kLarge;
    for (uint32_t n = 0u; n <= pool.count; ++n) {
        const uint32_t i = low ? n : pool.count - n; /* the gap before used[i] */
        const uint64_t start = i == 0u ? pool.base : pool.used[i - 1u].pa + pool.used[i - 1u].size;
        const uint64_t end = i == pool.count ? pool.end : pool.used[i].pa;
        if (end - start < size) continue;
        const uint64_t at = low ? round_up(start, align) : (end - size) & ~(align - 1u);
        if (at < start || at + size > end) continue;
        for (uint32_t k = pool.count++; k > i; --k)
            pool.used[k] = pool.used[k - 1u];
        pool.used[i] = {at, size, tag};
        return at;
    }
    return 0u;
}

bool pool_reserve(Pool &pool, uint64_t pa, uint64_t size, uint32_t tag) noexcept {
    if (pool.count != 0u || pool.capacity == 0u || size == 0u || pa < pool.base || pa >= pool.end ||
        size > pool.end - pa)
        return false;
    pool.used[pool.count++] = {pa, size, tag};
    pool.reserved = size;
    return true;
}

Extent *pool_find(Pool &pool, uint64_t pa) noexcept {
    uint32_t low = 0u, high = pool.count;
    while (low < high) {
        const uint32_t mid = (low + high) / 2u;
        Extent &extent = pool.used[mid];
        if (pa < extent.pa)
            high = mid;
        else if (pa >= extent.pa + extent.size)
            low = mid + 1u;
        else
            return &extent;
    }
    return nullptr;
}

uint64_t pool_free(const Pool &pool) noexcept {
    uint64_t free = pool.end - pool.base;
    for (uint32_t i = 0u; i < pool.count; ++i)
        free -= pool.used[i].size;
    return free;
}

void pool_give(Pool &pool, uint64_t pa) noexcept {
    Extent *extent = pool_find(pool, pa);
    if (!extent) return;
    --pool.count;
    for (auto i = static_cast<uint32_t>(extent - pool.used); i < pool.count; ++i)
        pool.used[i] = pool.used[i + 1u];
}

} // namespace malum::mali
