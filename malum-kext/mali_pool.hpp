#pragma once

#include <stdint.h>

namespace malum::mali {

struct Extent {
    uint64_t pa, size;
    uint32_t tag;
};
/* Physical memory that macOS does not manage, handed out first fit from a list sorted by address: large pieces from the
 * bottom, small ones from the top, so that these do not divide the room for the large ones. No locks. */
constexpr uint64_t kLarge = 1u << 20;
struct Pool {
    uint64_t base, end;
    uint64_t reserved; /* of these, what pool_reserve() took */
    Extent *used;
    uint32_t count, capacity;
};

constexpr uint64_t round_up(uint64_t value, uint64_t align) noexcept {
    return (value + align - 1u) & ~(align - 1u);
}

/* `pieces`: how many there can be at once */
bool pool_init(Pool &pool, uint64_t base, uint64_t end, uint32_t pieces) noexcept;
/* The address, 0 if there is no room. `align` is a power of two. */
uint64_t pool_take(Pool &pool, uint64_t size, uint64_t align, uint32_t tag) noexcept;
/* What lies between and is not the pool's, before anything is taken: `pa` to `pa + size` stays out for good. */
bool pool_reserve(Pool &pool, uint64_t pa, uint64_t size, uint32_t tag) noexcept;
/* The piece that holds `pa`, or null */
Extent *pool_find(Pool &pool, uint64_t pa) noexcept;
uint64_t pool_free(const Pool &pool) noexcept;
constexpr uint64_t pool_size(const Pool &pool) noexcept {
    return pool.end - pool.base - pool.reserved;
}
void pool_give(Pool &pool, uint64_t pa) noexcept;

} // namespace malum::mali
