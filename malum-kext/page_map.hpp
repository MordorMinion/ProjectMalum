#pragma once
/* Which pages of a small piece of memory are in use, first fit. No locks. */

#include <stdint.h>

namespace malum {

template <uint32_t Pages> struct PageMap {
    static_assert(Pages % 64u == 0u);
    static constexpr uint32_t kNone = ~0u;
    uint64_t used[Pages / 64u];

    constexpr bool taken(uint32_t page) const noexcept {
        return (used[page / 64u] >> (page % 64u) & 1u) != 0u;
    }

    /* The first of `count` pages in a row that begin at a multiple of `align` (a power of two), kNone when there are none */
    constexpr uint32_t take(uint32_t count, uint32_t align) noexcept {
        if (count == 0u || count > Pages) return kNone;
        for (uint32_t first = 0u; first <= Pages - count;) {
            uint32_t n = 0u;
            while (n < count && !taken(first + n))
                ++n;
            if (n == count) {
                set(first, count, true);
                return first;
            }
            first = (first + n + align) & ~(align - 1u); /* behind the page that is in the way */
        }
        return kNone;
    }
    constexpr void give(uint32_t first, uint32_t count) noexcept { set(first, count, false); }

  private:
    constexpr void set(uint32_t first, uint32_t count, bool value) noexcept {
        for (uint32_t page = first; page < first + count; ++page) {
            const uint64_t bit = 1ULL << (page % 64u);
            used[page / 64u] = value ? used[page / 64u] | bit : used[page / 64u] & ~bit;
        }
    }
};

} // namespace malum
