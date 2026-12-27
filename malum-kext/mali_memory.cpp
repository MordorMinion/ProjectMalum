/* The Mali's memory (mali_rk3588.cpp): buffers and where they come from, page tables, hardware address spaces. */

#include "mali_memory.hpp"
#include "mali_csf_abi.hpp"
#include "mali_regs.hpp"
#include "mali_surface.hpp"

namespace malum::mali {

using platform::dsb_sy;

MmioRegion g_gpu{};
MmioRegion g_kernel{};
Pool g_kernel_pool{}, g_bo_pool{};
State *g = nullptr;

namespace {

void write64(uint32_t off, uint64_t value) noexcept {
    g_gpu.wr32(off, static_cast<uint32_t>(value));
    g_gpu.wr32(off + 4u, static_cast<uint32_t>(value >> 32));
}

uint8_t *kernel_va(uint64_t pa) noexcept {
    return const_cast<uint8_t *>(g_kernel.raw()) + (pa - (g_kernel_pool.base - kFirmwareMax));
}

/* How much of a buffer page tables point at. `size` wraps around when an entry goes away. */
void count_mapping(uint64_t pa, uint64_t size) noexcept {
    const Extent *extent = pool_find(g_bo_pool, pa);
    if (extent && extent->tag < kBos) g->bo[extent->tag].mapped += size;
}

bool as_command(uint32_t as, uint32_t command) noexcept {
    g_gpu.wr32(as_reg(as, kAsCommand), command);
    return wait_ms(100u, [as] { return (g_gpu.rd32(as_reg(as, kAsStatus)) & 1u) == 0u; });
}

bool caches_flush() noexcept {
    g_gpu.wr32(kIrqClear, kCachesFlushed);
    g_gpu.wr32(kCommand, kFlushCaches);
    return wait_ms(100u, [] { return (g_gpu.rd32(kIrqRaw) & kCachesFlushed) != 0u; });
}

/* Make changed page table entries for `start` to `end` visible. Work that uses these addresses waits meanwhile, so no others
 * are locked. The order is that of Linux's Panthor, which does not use the MMU's own flush commands any more. */
bool as_flush(uint32_t as, uint64_t start, uint64_t end) noexcept {
    /* The lock is on an aligned power of two, at least 32 KiB, given as its exponent minus one. */
    const uint64_t differ = (start ^ (end - 1u)) | 0x7fffu;
    const uint32_t width = 63u - static_cast<uint32_t>(__builtin_clzll(differ));
    write64(as_reg(as, kAsLock), (start & ~((2ULL << width) - 1u)) | width);
    if (!as_command(as, kAsLockCmd)) return false;
    const bool flushed = caches_flush();
    return as_command(as, kAsUnlock) && flushed;
}

/* The next vm_flush() is for these addresses too. */
void changed(Vm &vm, uint64_t start, uint64_t end) noexcept {
    if (vm.changed_end == 0u || start < vm.changed) vm.changed = start;
    if (end > vm.changed_end) vm.changed_end = end;
}

} // namespace

/* Memory that the driver itself reads or writes, cleared */
bool take(Block &block, size_t size, size_t align) noexcept {
    size = round_up(size, align);
    const uint64_t pa = pool_take(g_kernel_pool, size, align, 0u);
    if (pa == 0u) return false;
    block = {kernel_va(pa), pa, size};
    auto *words = reinterpret_cast<volatile uint64_t *>(block.va);
    for (size_t i = 0u; i < size / 8u; ++i)
        words[i] = 0u;
    return true;
}

void give(Block &block) noexcept {
    if (block.va) pool_give(g_kernel_pool, block.pa);
    block = {};
}

/* A program can destroy a buffer and keep its own mapping, which holds a reference to the descriptor: the memory must not
 * become another program's before that is gone. A surface's memory is not ours to give. */
bool client_maps(const Bo &bo) noexcept {
    constexpr uint32_t kSlotGetRetainCount = kpi::kSlotGetMetaClass - 4u;
    if (bo.import != 0u || !bo.md) return false;
    const auto *vtable = *reinterpret_cast<int (*const *const *)(const void *)>(bo.md);
    return vtable[kSlotGetRetainCount](bo.md) > 1;
}

/* The caller has made sure that no address space maps it any more. */
void bo_free(Bo &bo) noexcept {
    if (bo.import != 0u) {
        if (g->import[bo.import - 1u].surface.borrowed) g->borrowed -= bo.size;
        surface_close(g->import[bo.import - 1u].surface);
        g->import[bo.import - 1u] = {};
    } else {
        if (bo.md) kpi_OSObject_release(reinterpret_cast<const OSObject *>(bo.md));
        pool_give(g_bo_pool, bo.pa);
    }
    if (bo.closed) --g->closed;
    bo = {};
}

uint32_t bo_free_entry() noexcept {
    for (uint32_t n = 0u; n < kBos; ++n) {
        const uint32_t i = (g->next_bo + n) % kBos;
        if (g->bo[i].owner != 0u) continue;
        g->next_bo = i + 1u;
        return i;
    }
    return kBos;
}

/* Cleared, except for `first_word`. Returns the handle, 0 when there is no memory. */
uint32_t bo_alloc(uintptr_t owner, uint64_t size, uint64_t first_word) noexcept {
    if (size == 0u || size > pool_size(g_bo_pool)) return 0u;
    size = round_up(size, kUserPage);
    const uint32_t i = bo_free_entry();
    if (i == kBos) return 0u;
    const uint64_t pa = pool_take(g_bo_pool, size, size >= kBlock ? kBlock : kUserPage, i);
    if (pa == 0u) return 0u;
    Bo &bo = g->bo[i];
    bo = {owner, pa, size, 0u, kpi_IOMemoryDescriptor_withPhysicalAddress(pa, size, kIODirectionInOut),
          false, 0u};
    IOMemoryMap *map = bo.md ? kpi_IOMemoryDescriptor_map(bo.md, kMapAnywhere | kMapWriteCombined) : nullptr;
    const uintptr_t va = map ? kpi_IOMemoryMap_getVirtualAddress(map) : 0u;
    if (va != 0u) {
        kpi_bzero(reinterpret_cast<void *>(va), size);
        *reinterpret_cast<volatile uint64_t *>(va) = first_word;
        dsb_sy();
    }
    if (map) kpi_OSObject_release(reinterpret_cast<const OSObject *>(map));
    if (va == 0u) {
        bo_free(bo);
        return 0u;
    }
    return i + 1u;
}

/* Map `size` bytes at `pa` with the attributes `leaf`, or unmap them when `leaf` is 0. All values are multiples of 4 KiB.
 * What was mapped there before is replaced. The caller flushes the address space. False: no memory for a table, and part
 * of the range is done. */
bool map_range(uint32_t vm, uint64_t va, uint64_t size, uint64_t pa, uint64_t leaf) noexcept {
    const auto table_at = [](uint64_t entry) {
        return reinterpret_cast<volatile uint64_t *>(kernel_va(entry & kPteAddress));
    };
    const uint64_t first = va, end = va + size;
    if (size != 0u) changed(g->vm[vm], first, end);
    while (va < end) {
        const uint64_t window = (va & ~(uint64_t{kBlock} - 1u)) + kBlock;
        const uint64_t stop = window < end ? window : end;
        auto *table = reinterpret_cast<volatile uint64_t *>(g->vm[vm].root.va);
        Block next{};
        uint32_t shift = 39u;
        for (; shift > 21u; shift -= 9u) {
            volatile uint64_t &entry = table[va >> shift & 0x1ffu];
            if (entry == 0u && leaf != 0u) {
                if (!take(next, kPage)) return false;
                entry = next.pa | kPteTable;
            }
            if (entry == 0u) break;
            table = table_at(entry);
        }
        if (shift > 21u) { /* nothing to unmap below this entry */
            va = ((va >> shift) + 1u) << shift;
            continue;
        }
        volatile uint64_t &entry = table[va >> 21 & 0x1ffu];
        const bool whole = stop - va == kBlock;
        if (entry == 0u && leaf == 0u) {
            va = stop;
            continue;
        }
        if (whole && (entry & 3u) != kPteTable && (leaf == 0u || pa % kBlock == 0u)) {
            if (entry != 0u) count_mapping(entry & kPteAddress, 0u - uint64_t{kBlock});
            if (leaf != 0u) count_mapping(pa, kBlock);
            entry = leaf != 0u ? pa | kPteBlock | leaf : 0u;
        } else {
            if ((entry & 3u) != kPteTable) { /* nothing, or a block of which only a part changes */
                const uint64_t old = entry;
                if (!take(next, kPage)) return false;
                for (uint32_t i = 0u; i < 512u && old != 0u; ++i)
                    reinterpret_cast<volatile uint64_t *>(next.va)[i] = (old + i * kPage) | kPteTable;
                if (old != 0u) {
                    entry = 0u;
                    dsb_sy();
                    changed(g->vm[vm], window - kBlock, window);
                    if (!vm_flush(vm)) return false;
                    changed(g->vm[vm], first, end);
                }
                entry = next.pa | kPteTable;
            }
            volatile uint64_t *pages = table_at(entry);
            if (leaf != 0u) count_mapping(pa, stop - va);
            for (uint64_t at = va; at < stop; at += kPage) {
                volatile uint64_t &page = pages[at >> 12 & 0x1ffu];
                if (page != 0u) count_mapping(page & kPteAddress, 0u - uint64_t{kPage});
                page = leaf != 0u ? (pa + (at - va)) | kPteTable | leaf : 0u;
            }
        }
        pa += stop - va;
        va = stop;
    }
    dsb_sy();
    return true;
}

/* Tables only: what they map has been unmapped. */
void free_tables(Block &root) noexcept {
    const auto entries = [](uint64_t pa) { return reinterpret_cast<volatile uint64_t *>(kernel_va(pa)); };
    for (uint32_t a = 0u; root.va && a < 512u; ++a) {
        const uint64_t second = entries(root.pa)[a] & kPteAddress;
        for (uint32_t b = 0u; second != 0u && b < 512u; ++b) {
            const uint64_t third = entries(second)[b] & kPteAddress;
            for (uint32_t c = 0u; third != 0u && c < 512u; ++c)
                if (const uint64_t entry = entries(third)[c]; (entry & 3u) == kPteTable)
                    pool_give(g_kernel_pool, entry & kPteAddress);
            if (third != 0u) pool_give(g_kernel_pool, third);
        }
        if (second != 0u) pool_give(g_kernel_pool, second);
    }
    give(root);
}

bool as_set(uint32_t as, uint64_t table, uint64_t attributes, uint64_t config) noexcept {
    write64(as_reg(as, kAsTable), table);
    write64(as_reg(as, kAsMemAttr), attributes);
    write64(as_reg(as, kAsConfig), config);
    return as_command(as, kAsUpdate) && caches_flush();
}

/* Switch a Vm on in a hardware address space. */
bool as_enable(uint32_t as, uint32_t vm) noexcept {
    const uint64_t va_bits = g_gpu.rd32(kMmuFeatures) & 0xffu;
    return as_set(as, g->vm[vm].root.pa, kMemAttr, 2ULL << 24 | 1ULL << 30 | 6u | (55u - va_bits) << 6);
}

/* Changed page table entries are visible after this. A Vm that has no address space now gets a clean one later. */
bool vm_flush(uint32_t vm) noexcept {
    Vm &space = g->vm[vm];
    const bool needed = (vm == 0u || space.as != 0u) && space.changed_end != 0u;
    if (needed && !as_flush(space.as, space.changed, space.changed_end)) return false;
    space.changed = space.changed_end = 0u;
    return true;
}

/* Take the hardware address space away. The groups in it have no slot. */
bool vm_off(uint32_t vm) noexcept {
    const uint32_t as = g->vm[vm].as;
    if (as == 0u) return true;
    if (!as_set(as, 0u, 0u, 1u)) return false;
    g->space[as] = 0u;
    g->vm[vm].as = 0u;
    return true;
}

/* After an unmap: closed buffers whose last mapping is gone. */
void sweep() noexcept {
    if (g->closed == 0u) return;
    for (Bo &bo : g->bo)
        if (bo.owner != 0u && bo.closed && bo.mapped == 0u && !client_maps(bo)) bo_free(bo);
}
bool flush_and_sweep(uint32_t vm) noexcept {
    if (!vm_flush(vm)) return false; /* the GPU may still use the memory: keep it */
    sweep();
    return true;
}

/* One more chunk, which begins with the address of the next one. False: no memory. */
bool heap_extend(Heap &heap, uint64_t link) noexcept {
    const uint64_t va = heap.first_va + heap.chunk_count * heap.chunk_stride;
    const uint32_t chunk = bo_alloc(kKernelOwner, heap.chunk_size, link);
    if (chunk == 0u) return false;
    heap.chunks[heap.chunk_count++] = chunk;
    return map_range(heap.vm, va, heap.chunk_size, g->bo[chunk - 1u].pa, kLeafGpuCached);
}

/* A job has filled its heap: more chunks for it, half as many as it has but no more than 8 at once. `first` leads to the
 * others up to `last`, as the chunks of heap_create() do. Both 0: the firmware waits for memory that finished pictures give
 * back, or runs the client's handler, which draws what there is so far. As Panthor's group_process_tiler_oom, which gives
 * one chunk. */
void heap_grow(uint32_t vm, HeapAnswer &answer, uint64_t heap_address, uint64_t &first,
               uint64_t &last) noexcept {
    const uint64_t slot = (heap_address - g->vm[vm].heap_contexts_va) / kHeapContextSize;
    first = last = 0u;
    if (answer.rendered > answer.tiled || answer.tiled >= answer.started) return;
    for (Heap &heap : g->heap) {
        if (heap.owner == 0u || heap.vm != vm || heap.slot != slot) continue;
        const uint32_t wanted = heap.chunk_count / 2u < 8u ? heap.chunk_count / 2u + 1u : 8u;
        for (; answer.chunks < wanted && heap.chunk_count < heap.max_chunks && pool_free(g_bo_pool) >= kSpare;
             ++answer.chunks) {
            if (!heap_extend(heap, first)) break;
            first = (heap.first_va + (heap.chunk_count - 1u) * heap.chunk_stride) | heap.chunk_size >> 12;
            if (last == 0u) last = first;
        }
        if (!vm_flush(vm)) first = last = 0u;
        return;
    }
}

void heap_free(Heap &heap) noexcept {
    Vm &vm = g->vm[heap.vm];
    for (uint32_t i = 0u; i < heap.chunk_count; ++i) {
        Bo &bo = g->bo[heap.chunks[i] - 1u];
        if (!bo.closed) ++g->closed;
        bo.closed = true;
        (void)map_range(heap.vm, heap.first_va + i * heap.chunk_stride, bo.size, 0u, 0u);
    }
    (void)flush_and_sweep(heap.vm);
    vm.heaps &= ~(1ULL << heap.slot);
    heap = {};
}

/* Who has the memory, when there is none left */
void report_memory(uint64_t asked) noexcept {
    static uint64_t told;
    if (told != 0u && now_usec() - told < 5000000u) return;
    told = now_usec();
    klog("[MALUM-MALI] no memory for %llu KiB: %llu of %llu MiB free in %u pieces, %u closed buffers; %llu "
         "of %llu "
         "MiB borrowed from macOS\n",
         asked >> 10, pool_free(g_bo_pool) >> 20, pool_size(g_bo_pool) >> 20, g_bo_pool.count, g->closed,
         g->borrowed >> 20, g->borrow_most >> 20);
    for (const Vm &vm : g->vm) {
        uint64_t buffers = 0u, closed = 0u, heaps = 0u;
        uint32_t count = 0u;
        if (vm.owner <= kKernelOwner) continue;
        for (const Bo &bo : g->bo) {
            if (bo.owner != vm.owner || bo.import != 0u) continue;
            ++count;
            buffers += bo.size;
            if (bo.closed) closed += bo.size;
        }
        for (const Heap &heap : g->heap)
            if (heap.owner == vm.owner) heaps += uint64_t{heap.chunk_count} * heap.chunk_size;
        if (buffers + heaps >= 16u << 20)
            klog("[MALUM-MALI]  process %d: %u buffers with %llu MiB, of these closed %llu, heaps %llu MiB\n",
                 vm.pid, count, buffers >> 20, closed >> 20, heaps >> 20);
    }
}

/* The last part of the memory is for clients that do not have much yet: a program that takes all it can get must not leave
 * the desktop without any. */
bool may_have(uintptr_t owner, uint64_t size) noexcept {
    const uint64_t left = pool_free(g_bo_pool);
    if (left >= kSpare && left - kSpare >= size) return true;
    uint64_t has = 0u;
    for (const Bo &bo : g->bo)
        if (bo.owner == owner && bo.import == 0u) has += bo.size;
    return has < pool_size(g_bo_pool) / 4u;
}

} // namespace malum::mali
