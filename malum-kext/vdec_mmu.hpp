#pragma once
/* Page tables of two memory units: the RK3588's own (rk3588_vdec_tables.hpp), and VeriSilicon's, which the AV1 decoder has. Without I/O, so
 * that tests/vdec_mmu_driver.cpp can run it.
 * VeriSilicon's words: hantro_mmu.c (MIT or GPL, used under MIT; docs/rk3588/licensing.md). */

#include "rk3588_vdec_tables.hpp"

namespace malum::vdec {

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

} // namespace malum::vdec
