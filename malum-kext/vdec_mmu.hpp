#pragma once
/* Page tables of Rockchip's IOMMU version 2, which the video decoder and the display controller have: two levels of 1024 words, for
 * 32 bits of address and 40 of memory. Without I/O, so that tests/vdec_mmu_driver.cpp can run it.
 * Format of the entries: Linux, rockchip-iommu.c (GPL-2.0; docs/rk3588/licensing.md). */

#include <stddef.h>
#include <stdint.h>

namespace malum::vdec {

constexpr uint32_t kTableWords = 1024u, kPageBytes = 0x1000u;
constexpr uint32_t kValid = 1u, kRead = 2u, kWrite = 4u;

/* Bits 32 to 35 of the address are in 8 to 11 of the entry, and 36 to 39 in 4 to 7. */
constexpr uint32_t entry_for(uint64_t pa, uint32_t flags) noexcept {
    return static_cast<uint32_t>(pa & 0xfffff000u) | static_cast<uint32_t>(pa >> 32 & 0xfu) << 8 |
           static_cast<uint32_t>(pa >> 36 & 0xfu) << 4 | flags;
}
constexpr uint64_t entry_address(uint32_t entry) noexcept {
    return (entry & 0xfffff000u) | static_cast<uint64_t>(entry >> 8 & 0xfu) << 32 |
           static_cast<uint64_t>(entry >> 4 & 0xfu) << 36;
}

/* The memory all tables come from: pages in one piece. */
constexpr uint32_t kTables = 1024u;
struct Tables {
    volatile uint32_t *words;
    uint64_t pa;
    uint8_t used[kTables];
};

inline uint32_t table_take(Tables &t) noexcept {
    for (uint32_t i = 0u; i < kTables; ++i) {
        if (t.used[i]) continue;
        t.used[i] = 1u;
        for (uint32_t w = 0u; w < kTableWords; ++w)
            t.words[i * kTableWords + w] = 0u;
        return i;
    }
    return kTables;
}
inline volatile uint32_t *table_words(Tables &t, uint32_t entry) noexcept {
    return t.words + (entry_address(entry) - t.pa) / 4u;
}

/* False: no table left; then a part may be mapped. All values are multiples of kPageBytes. */
inline bool mmu_map(Tables &t, uint32_t directory, uint32_t address, uint64_t pa, uint64_t size) noexcept {
    volatile uint32_t *first = t.words + directory * kTableWords;
    volatile uint32_t *second = nullptr; /* the tables are not cached: one read for all entries of a table */
    for (uint64_t at = 0u; at < size; at += kPageBytes) {
        const uint32_t va = address + static_cast<uint32_t>(at), index = va >> 12 & 0x3ffu;
        if (!second || index == 0u) {
            uint32_t entry = first[va >> 22];
            if (entry == 0u) {
                const uint32_t table = table_take(t);
                if (table == kTables) return false;
                first[va >> 22] = entry = entry_for(t.pa + uint64_t{table} * kPageBytes, kValid);
            }
            second = table_words(t, entry);
        }
        second[index] = entry_for(pa + at, kValid | kRead | kWrite);
    }
    return true;
}
/* Tables stay with their directory until mmu_free(). */
inline void mmu_unmap(Tables &t, uint32_t directory, uint32_t address, uint64_t size) noexcept {
    volatile uint32_t *first = t.words + directory * kTableWords;
    for (uint64_t at = 0u; at < size; at += kPageBytes) {
        const uint32_t va = address + static_cast<uint32_t>(at);
        if (first[va >> 22] != 0u) table_words(t, first[va >> 22])[va >> 12 & 0x3ffu] = 0u;
    }
}
inline void mmu_free(Tables &t, uint32_t directory) noexcept {
    volatile uint32_t *first = t.words + directory * kTableWords;
    for (uint32_t i = 0u; i < kTableWords; ++i) {
        if (first[i] != 0u) t.used[(entry_address(first[i]) - t.pa) / kPageBytes] = 0u;
        first[i] = 0u;
    }
    t.used[directory] = 0u;
}

} // namespace malum::vdec
