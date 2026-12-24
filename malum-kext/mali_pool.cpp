#include "mali_pool.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::mali {

namespace {
constexpr uint32_t kExtents = 8192u;
}

bool pool_init(Pool &pool, uint64_t base, uint64_t end) noexcept {
    pool = {base, end, static_cast<Extent *>(kpi_IOMallocData(kExtents * sizeof(Extent))), 0u, kExtents};
    return pool.used != nullptr;
}

uint64_t pool_take(Pool &pool, uint64_t size, uint64_t align, uint32_t tag) noexcept {
    if (pool.count == pool.capacity || size == 0u || size > pool.end - pool.base) return 0u;
    uint64_t at = round_up(pool.base, align);
    uint32_t i = 0u;
    for (; i < pool.count && pool.used[i].pa < at + size; ++i)
        at = round_up(pool.used[i].pa + pool.used[i].size, align);
    if (at + size > pool.end) return 0u;
    for (uint32_t k = pool.count++; k > i; --k)
        pool.used[k] = pool.used[k - 1u];
    pool.used[i] = {at, size, tag};
    return at;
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

void pool_give(Pool &pool, uint64_t pa) noexcept {
    Extent *extent = pool_find(pool, pa);
    if (!extent) return;
    --pool.count;
    for (auto i = static_cast<uint32_t>(extent - pool.used); i < pool.count; ++i)
        pool.used[i] = pool.used[i + 1u];
}

} // namespace ravyn::mali
