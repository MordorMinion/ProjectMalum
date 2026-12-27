/* Runs malum-kext/mali_pool.cpp against a map of its pages. Built and started by test_rk3588_mali_pool.py. */
#include "mali_pool.hpp"
#include "vma2_kpi.hpp"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>

using namespace malum::mali;

void *kpi_IOMallocData(size_t size) {
    return std::malloc(size);
}

namespace {

constexpr uint64_t kBase = 0x68000000u, kEnd = kBase + (512u << 20), kPage = 0x4000u;
constexpr uint32_t kPieces = 32768u;

int fail(const char *what) {
    std::printf("FAIL %s\n", what);
    return 1;
}

int random_steps() {
    Pool pool;
    if (!pool_init(pool, kBase, kEnd, kPieces)) return fail("init");
    std::mt19937 random(1u);
    std::map<uint64_t, uint64_t> model; /* address, size */
    uint64_t used = 0u;
    unsigned refused = 0u;
    for (uint32_t step = 0u; step < 60000u; ++step) {
        if (random() % 5u < 3u) {
            const bool large = random() % 8u == 0u;
            const uint64_t size = large ? (1u + random() % 12u) * 0x100000ull : (1u + random() % 32u) * kPage;
            const uint64_t align = size >= 0x200000u ? 0x200000u : kPage;
            const uint64_t at = pool_take(pool, size, align, step);
            if (at == 0u) {
                ++refused;
                continue;
            }
            if (at % align != 0u || at < kBase || at + size > kEnd) return fail("place");
            const auto next = model.lower_bound(at);
            if (next != model.end() && next->first < at + size) return fail("overlaps the next piece");
            if (next != model.begin() && std::prev(next)->first + std::prev(next)->second > at)
                return fail("overlaps the piece before");
            model[at] = size;
            used += size;
            const Extent *extent = pool_find(pool, at + size - 1u);
            if (!extent || extent->pa != at || extent->tag != step) return fail("find");
        } else if (!model.empty()) {
            auto it = model.lower_bound(kBase + random() % (kEnd - kBase));
            if (it == model.end()) it = model.begin();
            pool_give(pool, it->first);
            if (pool_find(pool, it->first)) return fail("a piece that was given back is still there");
            used -= it->second;
            model.erase(it);
        }
        if (pool.count != model.size() || pool_free(pool) != kEnd - kBase - used) return fail("count");
    }
    return refused == 0u ? fail("the pool was never full") : 0;
}

/* Small pieces that stay, taken in turns with large ones that go, leave the room for a large one in one piece. */
int small_ones_do_not_divide() {
    Pool pool;
    if (!pool_init(pool, kBase, kEnd, kPieces)) return fail("init");
    for (uint32_t i = 0u; i < 56u; ++i) {
        const uint64_t large = pool_take(pool, 8u << 20, 0x200000u, i);
        if (large == 0u || pool_take(pool, kPage, kPage, i) == 0u) return fail("take");
        if (i % 2u == 0u) pool_give(pool, large);
    }
    while (pool.count != 0u && pool.used[0].size >= kLarge)
        pool_give(pool, pool.used[0].pa);
    return pool_take(pool, 500u << 20, 0x200000u, 0u) != 0u ? 0 : fail("small pieces divide the pool");
}

/* The list takes as many pieces as it was made for, not one more, and goes on after one was given back. */
int as_many_as_asked() {
    Pool pool;
    if (!pool_init(pool, kBase, kEnd, 9000u)) return fail("init");
    uint64_t last = 0u;
    for (uint32_t i = 0u; i < 9000u; ++i)
        if ((last = pool_take(pool, kPage, kPage, i)) == 0u) return fail("a piece of 9000");
    if (pool_take(pool, kPage, kPage, 0u) != 0u) return fail("a piece more than the list has room for");
    pool_give(pool, last);
    return pool_take(pool, kPage, kPage, 0u) == last ? 0 : fail("the place of one that was given back");
}

/* What was reserved is never handed out, does not count, and the largest piece fits in the larger part. */
int around_a_gap() {
    constexpr uint64_t kGap = kBase + (128u << 20), kGapSize = 64u << 20;
    Pool pool;
    if (!pool_init(pool, kBase, kEnd, kPieces)) return fail("init");
    if (pool_reserve(pool, kEnd, kPage, 7u) || pool_reserve(pool, kGap, kEnd - kGap + 1u, 7u))
        return fail("a gap outside of the pool");
    if (!pool_reserve(pool, kGap, kGapSize, 7u) || pool_reserve(pool, kBase, kPage, 7u))
        return fail("reserve");
    if (pool_size(pool) != kEnd - kBase - kGapSize || pool_free(pool) != pool_size(pool)) return fail("size");
    if (pool_take(pool, 384u << 20, kPage, 1u) != 0u) return fail("a piece over the gap");
    if (pool_take(pool, 320u << 20, kPage, 1u) != kGap + kGapSize) return fail("the larger part");
    uint64_t taken = 0u;
    while (const uint64_t at = pool_take(pool, 1u << 20, 1u << 20, 2u)) {
        if (at + (1u << 20) > kGap && at < kGap + kGapSize) return fail("a piece in the gap");
        taken += 1u << 20;
    }
    const Extent *gap = pool_find(pool, kGap + kPage);
    return taken == 128u << 20 && pool_free(pool) == 0u && gap && gap->tag == 7u ? 0
                                                                                 : fail("the smaller part");
}

} // namespace

int main() {
    Pool pool;
    if (!pool_init(pool, kBase, kEnd, kPieces)) return fail("init");
    if (pool_take(pool, 0u, kPage, 0u) != 0u || pool_take(pool, kEnd - kBase + 1u, kPage, 0u) != 0u)
        return fail("impossible sizes");
    if (pool_take(pool, kEnd - kBase, kPage, 0u) != kBase || pool_take(pool, kPage, kPage, 0u) != 0u)
        return fail("all of it");
    return random_steps() + small_ones_do_not_divide() + as_many_as_asked() + around_a_gap();
}
