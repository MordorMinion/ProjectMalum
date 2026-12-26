#pragma once
/* The Mali's memory: what mali_memory.cpp does for mali_rk3588.cpp. Everything here is called with g_lock held. */

#include "mali_pool.hpp"
#include "mali_state.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace malum::mali {

constexpr size_t kPage = 0x1000u, kUserPage = 0x4000u, kBlock = 0x200000u;
constexpr uintptr_t kKernelOwner = 1u;
constexpr uint32_t kHeapContextSize = 64u;
constexpr size_t kFirmwareMax = 1u << 20;
constexpr uint32_t kMapAnywhere = 1u, kMapWriteCombined = 0x400u;

extern MmioRegion g_gpu;
extern MmioRegion g_kernel;
extern Pool g_kernel_pool, g_bo_pool;
extern State *g;

template <typename Pred> bool wait_ms(uint32_t ms, Pred &&pred) noexcept {
    return platform::wait_us_until(ms * 1000ULL, 10u, pred);
}

/* Memory that the driver itself reads or writes, cleared */
bool take(Block &block, size_t size, size_t align = kPage) noexcept;
void give(Block &block) noexcept;

bool client_maps(const Bo &bo) noexcept;
void bo_free(Bo &bo) noexcept;
void report_memory(uint64_t asked) noexcept;
bool may_have(uintptr_t owner, uint64_t size) noexcept;
uint32_t bo_free_entry() noexcept;
uint32_t bo_alloc(uintptr_t owner, uint64_t size, uint64_t first_word) noexcept;

bool map_range(uint32_t vm, uint64_t va, uint64_t size, uint64_t pa, uint64_t leaf) noexcept;
void free_tables(Block &root) noexcept;

bool as_set(uint32_t as, uint64_t table, uint64_t attributes, uint64_t config) noexcept;
bool as_enable(uint32_t as, uint32_t vm) noexcept;
bool vm_flush(uint32_t vm) noexcept;
bool vm_off(uint32_t vm) noexcept;
void sweep() noexcept;
bool flush_and_sweep(uint32_t vm) noexcept;

bool heap_extend(Heap &heap, uint64_t link) noexcept;
void heap_grow(uint32_t vm, HeapAnswer &answer, uint64_t heap_address, uint64_t &first,
               uint64_t &last) noexcept;
void heap_free(Heap &heap) noexcept;

} // namespace malum::mali
