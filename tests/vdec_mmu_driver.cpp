/* Runs malum-kext/vdec_mmu.hpp in ordinary memory. Built and started by test_vdec_mmu.py. */
#include "vdec_mmu.hpp"

#include <cstdio>
#include <vector>

using namespace malum::vdec;

namespace {

uint32_t g_words[kTables * kTableWords];
Tables g_tables{g_words, 0x1'2340'0000u, {}};

/* As the hardware walks: the memory address, 0 without a valid entry */
template <class Entries = RockchipEntries> uint64_t walk(uint32_t directory, uint32_t va) {
    const uint32_t first = g_words[directory * kTableWords + (va >> 22)];
    if ((first & 0xfu) != Entries::kTable) return 0u;
    const uint64_t table = Entries::address(first);
    if (table < g_tables.pa || table >= g_tables.pa + sizeof g_words || table % kPageBytes != 0u) return 0u;
    const uint32_t second = g_words[(table - g_tables.pa) / 4u + (va >> 12 & 0x3ffu)];
    return (second & 7u) == Entries::kPage ? Entries::address(second) + (va & 0xfffu) : 0u;
}
int fail(const char *what) {
    std::printf("FAIL %s\n", what);
    return 1;
}

} // namespace

int main() {
    for (const uint64_t pa : {uint64_t{0x0a000000}, uint64_t{0x3'fbff'f000}, uint64_t{0xff'ffff'f000}})
        if (entry_address(entry_for(pa, 7u)) != pa) return fail("40 bits of address");
    if (entry_for(0x12'3456'7000u, 1u) != 0x34567211u) return fail("where the upper bits go");
    using Other = VeriSiliconEntries;
    for (const uint64_t pa : {uint64_t{0x0a000000}, uint64_t{0x3'fbff'f000}, uint64_t{0xff'ffff'f000}})
        if (Other::address(Other::make(pa, 5u)) != pa) return fail("40 bits of address, VeriSilicon");
    if (Other::make(0x12'3456'7000u, 5u) != 0x34567125u) return fail("where VeriSilicon's upper bits go");
    const uint32_t v = table_take(g_tables);
    if (!mmu_map<Other>(g_tables, v, 0x003ff000u, 0x3'0000'0000u, 0x2000u) ||
        walk<Other>(v, 0x003ff000u) != 0x3'0000'0000u || walk<Other>(v, 0x00400004u) != 0x3'0000'1004u ||
        walk<Other>(v, 0x00401000u) != 0u)
        return fail("VeriSilicon's tables");
    mmu_unmap<Other>(g_tables, v, 0x003ff000u, 0x1000u);
    if (walk<Other>(v, 0x003ff000u) != 0u || walk<Other>(v, 0x00400000u) == 0u)
        return fail("unmap, VeriSilicon");
    mmu_free<Other>(g_tables, v);
    for (uint8_t used : g_tables.used)
        if (used) return fail("all of VeriSilicon's tables are free again");
    const uint32_t a = table_take(g_tables), b = table_take(g_tables);
    /* over the border of a second table, and the same addresses in another directory */
    if (!mmu_map(g_tables, a, 0x003f0000u, 0x2'0000'0000u, 0x20000u) ||
        !mmu_map(g_tables, b, 0x003f0000u, 0x1000u, 0x1000u))
        return fail("map");
    for (uint32_t at = 0u; at < 0x20000u; at += 0x800u)
        if (walk(a, 0x003f0000u + at) != 0x2'0000'0000u + at) return fail("walk");
    if (walk(b, 0x003f0000u) != 0x1000u || walk(b, 0x003f1000u) != 0u) return fail("directories are apart");
    if (walk(a, 0x003ef000u) != 0u || walk(a, 0x00410000u) != 0u) return fail("nothing beside it");
    mmu_unmap(g_tables, a, 0x003f8000u, 0x10000u);
    if (walk(a, 0x003f7000u) == 0u || walk(a, 0x003f8000u) != 0u || walk(a, 0x00407000u) != 0u ||
        walk(a, 0x00408000u) == 0u)
        return fail("unmap");
    mmu_free(g_tables, a);
    if (walk(a, 0x003f0000u) != 0u || walk(b, 0x003f0000u) != 0x1000u) return fail("free");
    /* all tables, not one more, and all again after they are given back */
    for (int round = 0; round < 2; ++round) {
        std::vector<uint32_t> taken;
        for (uint32_t t; (t = table_take(g_tables)) != kTables;)
            taken.push_back(t);
        if (taken.size() != kTables - 2u) return fail("number of tables"); /* b and its one table */
        if (mmu_map(g_tables, b, 0x80000000u, 0x1000u, 0x1000u)) return fail("a table that is not there");
        for (uint32_t t : taken)
            g_tables.used[t] = 0u;
    }
    std::printf("ok\n");
    return 0;
}
