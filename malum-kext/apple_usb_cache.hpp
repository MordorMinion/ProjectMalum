#pragma once
/* Cache maintenance for USB controllers that do not see the CPU's caches (from apple_usb.cpp) */

#include "apple_usb_port.hpp"

namespace malum::apple_usb {

/* Cache maintenance to the point of coherency over [va, va + len): DC CIVAC (clean+invalidate) or DC CVAC
 * (clean). The kernel's own routines are no-ops on this coherent-platform kernel. */
inline void dcache_maintain(uintptr_t va, uint64_t len, bool invalidate) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uint64_t line = 4ULL << ((ctr >> 16) & 0xFu);
    __asm__ volatile("dsb sy" ::: "memory");
    for (uintptr_t p = va & ~(line - 1u); p < va + len; p += line) {
        if (invalidate)
            __asm__ volatile("dc civac, %0" ::"r"(p) : "memory");
        else
            __asm__ volatile("dc cvac, %0" ::"r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

inline void dcache_clean_invalidate(uintptr_t va, uint64_t len) {
    dcache_maintain(va, len, true);
}

/* The same for a physical range, through port::cached_address(), which is only contiguous within a page. */
inline void dcache_maintain_phys(uint64_t pa, uint64_t len, bool invalidate) {
    constexpr uint64_t kPhysChunk = 0x4000u;
    while (len != 0u) {
        uint64_t n = kPhysChunk - (pa & (kPhysChunk - 1u));
        if (n > len) n = len;
        if (const uintptr_t va = port::cached_address(pa); va != 0u) dcache_maintain(va, n, invalidate);
        pa += n;
        len -= n;
    }
}

} // namespace malum::apple_usb
