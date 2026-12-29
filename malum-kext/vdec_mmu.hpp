#pragma once
/* Page tables of two memory units: the RK3588's own, which the video decoder, the display controller and the 2D engine have
 * (its words: rk3588_iommu.hpp), and VeriSilicon's, which the AV1 decoder has. Two levels of 1024 words. Without I/O, so that
 * tests/vdec_mmu_driver.cpp can run it.
 * VeriSilicon's words: hantro_mmu.c (MIT or GPL, used under MIT; docs/rk3588/licensing.md). */

#include "rk3588_iommu.hpp"

#include <stddef.h>
#include <stdint.h>

namespace malum::vdec {

constexpr uint32_t kTableWords = 1024u, kPageBytes = 0x1000u;

/* What mmu_map() writes: a word of the first level, one of the second, the address in either, and where addresses end. */
struct RockchipEntries {
    static constexpr uint64_t kEnd = 1ull << 34;
    static constexpr uint32_t table(uint64_t pa) noexcept { return iommu::table_entry(pa); }
    static constexpr uint32_t page(uint64_t pa) noexcept { return iommu::page_entry(pa); }
    static constexpr uint64_t address(uint32_t entry) noexcept { return iommu::entry_address(entry); }
};
/* Bit 0: there; bit 2: may be written. Bits 32 to 39 of the address are in 4 to 11 of the entry; bit 1 would raise an exception. */
struct VeriSiliconEntries {
    static constexpr uint64_t kEnd = 1ull << 40;
    static constexpr uint32_t table(uint64_t pa) noexcept {
        return static_cast<uint32_t>(pa & 0xfffff000u) | static_cast<uint32_t>(pa >> 32 & 0xffu) << 4 | 1u;
    }
    static constexpr uint32_t page(uint64_t pa) noexcept { return table(pa) | 4u; }
    static constexpr uint64_t address(uint32_t entry) noexcept {
        return (entry & 0xfffff000u) | static_cast<uint64_t>(entry >> 4 & 0xffu) << 32;
    }
};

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
template <class Entries> inline volatile uint32_t *table_words(Tables &t, uint32_t entry) noexcept {
    return t.words + (Entries::address(entry) - t.pa) / 4u;
}

/* False: no table left, or memory that the entries cannot name; then a part may be mapped. All values are multiples of kPageBytes. */
template <class Entries = RockchipEntries>
inline bool mmu_map(Tables &t, uint32_t directory, uint32_t address, uint64_t pa, uint64_t size) noexcept {
    if (size > Entries::kEnd || pa > Entries::kEnd - size) return false;
    volatile uint32_t *first = t.words + directory * kTableWords;
    volatile uint32_t *second = nullptr; /* the tables are not cached: one read for all entries of a table */
    for (uint64_t at = 0u; at < size; at += kPageBytes) {
        const uint32_t va = address + static_cast<uint32_t>(at), index = va >> 12 & 0x3ffu;
        if (!second || index == 0u) {
            uint32_t entry = first[va >> 22];
            if (entry == 0u) {
                const uint32_t table = table_take(t);
                if (table == kTables) return false;
                first[va >> 22] = entry = Entries::table(t.pa + uint64_t{table} * kPageBytes);
            }
            second = table_words<Entries>(t, entry);
        }
        second[index] = Entries::page(pa + at);
    }
    return true;
}
/* Tables stay with their directory until mmu_free(). */
template <class Entries = RockchipEntries>
inline void mmu_unmap(Tables &t, uint32_t directory, uint32_t address, uint64_t size) noexcept {
    volatile uint32_t *first = t.words + directory * kTableWords;
    for (uint64_t at = 0u; at < size; at += kPageBytes) {
        const uint32_t va = address + static_cast<uint32_t>(at);
        if (first[va >> 22] != 0u) table_words<Entries>(t, first[va >> 22])[va >> 12 & 0x3ffu] = 0u;
    }
}
template <class Entries = RockchipEntries> inline void mmu_free(Tables &t, uint32_t directory) noexcept {
    volatile uint32_t *first = t.words + directory * kTableWords;
    for (uint32_t i = 0u; i < kTableWords; ++i) {
        if (first[i] != 0u) t.used[(Entries::address(first[i]) - t.pa) / kPageBytes] = 0u;
        first[i] = 0u;
    }
    t.used[directory] = 0u;
}

} // namespace malum::vdec
