/* Mali-G610 (Valhall, command stream front end) of the RK3588 for macOS 27.2.1 (vma2).
 *
 * Turns the GPU on, loads Arm's firmware into the GPU's microcontroller (MCU), and gives clients buffers, address
 * spaces, command queues and tiler heaps (the calls of mali_uapi.h; the user client is mali_service.cpp).
 *
 * All GPU memory comes from RAM that macOS does not use, so a buffer is one contiguous piece. Every group keeps a
 * firmware slot and every address space a hardware one, which allows 8 groups and 7 address spaces at a time. There are
 * no interrupts: clients watch the job counters. A tiler heap does not grow.
 *
 * Sequences and tables are ported from Mali.cpp of https://github.com/Ken-u/Mali at 7167b67 (BSD-2-Clause-Patent, see
 * THIRD_PARTY_NOTICES.md), which follows Linux' Panthor driver. The firmware is Arm's arch10.8/mali_csffw.bin from
 * linux-firmware; the bootloader loads it, it is not part of this kernel. */

#include "mali_rk3588.hpp"
#include "mali_csf_abi.hpp"
#include "mali_pool.hpp"
#include "mali_uapi.h"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::mali {

namespace {

using platform::dsb_sy;
using platform::wait_us_until;

constexpr uint64_t kGpuPhys = 0xfb000000u;
constexpr size_t kGpuSize = 0x200000u;
constexpr size_t kMemorySize = 64u << 20; /* firmware, tables, rings: mapped here all the time */
constexpr size_t kBlock = 0x200000u;
constexpr size_t kUserPage = 0x4000u;
constexpr size_t kFirmwareMax = 1u << 20;
constexpr size_t kPage = 0x1000u;

constexpr uint32_t kGpuId = 0x0u, kMmuFeatures = 0x14u, kAsPresent = 0x18u, kIrqRaw = 0x20u,
                   kIrqClear = 0x24u, kIrqMask = 0x28u;
constexpr uint32_t kCommand = 0x30u, kFaultStatus = 0x3cu, kFaultAddress = 0x40u;
constexpr uint32_t kShaderPresent = 0x100u, kTilerPresent = 0x110u, kL2Present = 0x120u, kL2Ready = 0x160u;
constexpr uint32_t kL2PowerOn = 0x1a0u, kMcuControl = 0x700u, kMcuStatus = 0x704u;
constexpr uint32_t kJobIrqRaw = 0x1000u, kJobIrqClear = 0x1004u, kJobIrqMask = 0x1008u;
constexpr uint32_t kMmuIrqRaw = 0x2000u, kMmuIrqClear = 0x2004u, kMmuIrqMask = 0x2008u;
constexpr uint32_t kMaliG610 = 0xa867u, kSoftReset = 0x101u, kResetDone = 1u << 8, kJobGlobal = 1u << 31;

constexpr uint32_t doorbell(uint32_t id) noexcept {
    return 0x80000u + 0x10000u * id;
}
constexpr uint32_t as_reg(uint32_t as, uint32_t off) noexcept {
    return 0x2400u + (as << 6) + off;
}
constexpr uint32_t kAsTable = 0x0u, kAsMemAttr = 0x8u, kAsLock = 0x10u, kAsCommand = 0x18u, kAsFault = 0x1cu;
constexpr uint32_t kAsFaultAddress = 0x20u, kAsStatus = 0x28u, kAsConfig = 0x30u;
constexpr uint32_t kAsUpdate = 1u, kAsLockCmd = 2u, kAsFlush = 5u;

/* AArch64 stage 1 tables, 4 KiB granule, four levels. The GPU does not see the CPU's caches: index 0 is non-cached,
 * index 1 cached inside the GPU only. */
constexpr uint64_t kPteTable = 3u, kPteBlock = 1u, kPteUser = 1u << 6, kPteReadOnly = 1u << 7,
                   kPteAccessed = 1u << 10, kPteNotGlobal = 1u << 11;
constexpr uint64_t kPteOuter = 2u << 8, kPteInner = 3u << 8, kPteCached = 1u << 2, kPteNoExec = 1ULL << 54;
constexpr uint64_t kPteAddress = 0x0000fffffffff000ULL;
constexpr uint64_t kLeaf = kPteAccessed | kPteNotGlobal | kPteUser;
constexpr uint64_t kLeafData = kLeaf | kPteOuter | kPteNoExec;
constexpr uint64_t kLeafGpuCached = kLeaf | kPteInner | kPteCached | kPteNoExec;
constexpr uint64_t kMemAttr = 0x4c4c4c4c9c4c9f4cULL;

constexpr uint32_t kFwMagic = 0xc3f13a6eu, kFwHeader = 20u;
constexpr uint32_t kFwWrite = 1u << 1, kFwExec = 1u << 2, kFwCacheMask = 3u << 3, kFwCached = 1u << 3,
                   kFwProtected = 1u << 5;
constexpr uint32_t kSharedVa = 0x04000000u, kSharedEnd = 0x08000000u;

struct Block {
    uint8_t *va;
    uint64_t pa;
    size_t size;
};
struct Bo {
    uintptr_t owner; /* 0: free entry */
    uint64_t pa, size, mapped;
    IOMemoryDescriptor *md;
    bool closed;
};
struct Vm {
    uintptr_t owner;
    Block root, heap_contexts;
    uint64_t user_range, next_va, heap_contexts_va;
    uint64_t heaps; /* used slots of heap_contexts */
};
struct Heap {
    uintptr_t owner;
    uint32_t vm, slot, chunk_count, chunks[64];
    uint64_t first_va, chunk_stride;
};
struct Queue {
    Block ring;
    uint64_t insert, seqno;
};
struct Group {
    uintptr_t owner;
    uint32_t vm, queues;
    uint32_t fatal; /* queues that will not run again */
    Block sync;
    uint64_t sync_va;
    Queue queue[MALI_MAX_QUEUES];
};
/* What a firmware slot keeps in the MCU's address space, made at its first use */
struct Slot {
    Block pointers, suspend, protect;
    bool ready, stuck;
};

constexpr uint32_t kBos = 4096u, kVms = 8u, kGroups = 8u, kHeaps = 16u;
constexpr uintptr_t kKernelOwner = 1u;
constexpr uint32_t kHeapContextSize = 64u, kMaxRing = 0x40000u;
constexpr uint64_t kMaxUserRange = 1ULL << 47;
constexpr uint32_t kMapAnywhere = 1u, kMapWriteCombined = 0x400u;

struct State {
    Bo bo[kBos];
    Vm vm[kVms]; /* the index is the hardware address space; 0 is the MCU's */
    Heap heap[kHeaps];
    Group group[kGroups];
    Slot slot[kGroups];
};

MmioRegion g_gpu{};
MmioRegion g_kernel{};
Pool g_kernel_pool{}, g_bo_pool{};
State *g = nullptr;
IOLock *g_lock = nullptr;
Block g_shared{};
volatile GlobalInput *g_in = nullptr;
volatile GlobalOutput *g_out = nullptr;

template <typename Pred> bool wait_ms(uint32_t ms, Pred &&pred) noexcept {
    return wait_us_until(ms * 1000ULL, 10u, pred);
}

void write64(uint32_t off, uint64_t value) noexcept {
    g_gpu.wr32(off, static_cast<uint32_t>(value));
    g_gpu.wr32(off + 4u, static_cast<uint32_t>(value >> 32));
}

uint8_t *kernel_va(uint64_t pa) noexcept {
    return const_cast<uint8_t *>(g_kernel.raw()) + (pa - (g_kernel_pool.base - kFirmwareMax));
}

/* Memory that the driver itself reads or writes, cleared */
bool take(Block &block, size_t size, size_t align = kPage) noexcept {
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

/* The caller has made sure that no address space maps it any more. */
void bo_free(Bo &bo) noexcept {
    if (bo.md) kpi_OSObject_release(reinterpret_cast<const OSObject *>(bo.md));
    pool_give(g_bo_pool, bo.pa);
    bo = {};
}

/* Cleared, except for `first_word`. Returns the handle, 0 when there is no memory. */
uint32_t bo_alloc(uintptr_t owner, uint64_t size, uint64_t first_word) noexcept {
    if (size == 0u || size > g_bo_pool.end - g_bo_pool.base) return 0u;
    size = round_up(size, kUserPage);
    uint32_t i = 0u;
    while (i < kBos && g->bo[i].owner != 0u)
        ++i;
    if (i == kBos) return 0u;
    const uint64_t pa = pool_take(g_bo_pool, size, size >= kBlock ? kBlock : kUserPage, i);
    if (pa == 0u) return 0u;
    Bo &bo = g->bo[i];
    bo = {owner, pa, size, 0u, kpi_IOMemoryDescriptor_withPhysicalAddress(pa, size, kIODirectionInOut),
          false};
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

/* How much of a buffer page tables point at. `size` wraps around when an entry goes away. */
void count_mapping(uint64_t pa, uint64_t size) noexcept {
    if (const Extent *extent = pool_find(g_bo_pool, pa)) g->bo[extent->tag].mapped += size;
}

bool as_flush(uint32_t as) noexcept;

/* Map `size` bytes at `pa` with the attributes `leaf`, or unmap them when `leaf` is 0. All values are multiples of 4 KiB.
 * What was mapped there before is replaced. The caller flushes the address space. False: no memory for a table, and part
 * of the range is done. */
bool map_range(uint32_t as, uint64_t va, uint64_t size, uint64_t pa, uint64_t leaf) noexcept {
    const auto table_at = [](uint64_t entry) {
        return reinterpret_cast<volatile uint64_t *>(kernel_va(entry & kPteAddress));
    };
    const uint64_t end = va + size;
    while (va < end) {
        const uint64_t window = (va & ~(uint64_t{kBlock} - 1u)) + kBlock;
        const uint64_t stop = window < end ? window : end;
        auto *table = reinterpret_cast<volatile uint64_t *>(g->vm[as].root.va);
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
                    if (!as_flush(as)) return false;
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

bool as_command(uint32_t as, uint32_t command) noexcept {
    g_gpu.wr32(as_reg(as, kAsCommand), command);
    return wait_ms(100u, [as] { return (g_gpu.rd32(as_reg(as, kAsStatus)) & 1u) == 0u; });
}

/* Lock all addresses, then flush, which also unlocks: makes changed page table entries visible. */
bool as_flush(uint32_t as) noexcept {
    write64(as_reg(as, kAsLock), 63u);
    return as_command(as, kAsLockCmd) && as_command(as, kAsFlush);
}

bool as_set(uint32_t as, uint64_t table, uint64_t attributes, uint64_t config) noexcept {
    if (!as_flush(as)) return false;
    write64(as_reg(as, kAsTable), table);
    write64(as_reg(as, kAsMemAttr), attributes);
    write64(as_reg(as, kAsConfig), config);
    return as_command(as, kAsUpdate);
}

bool as_enable(uint32_t as) noexcept {
    const uint64_t va_bits = g_gpu.rd32(kMmuFeatures) & 0xffu;
    return as_set(as, g->vm[as].root.pa, kMemAttr, 2ULL << 24 | 1ULL << 30 | 6u | (55u - va_bits) << 6);
}

/* After an unmap: closed buffers whose last mapping is gone. */
bool flush_and_sweep(uint32_t as) noexcept {
    if (!as_flush(as)) return false; /* the GPU may still use the memory: keep it */
    for (Bo &bo : g->bo)
        if (bo.owner != 0u && bo.closed && bo.mapped == 0u) bo_free(bo);
    return true;
}

void report(const char *what) noexcept {
    klog("[MALUM-MALI] %s: MCU %u, irq gpu 0x%x job 0x%x mmu 0x%x, GPU fault 0x%x at 0x%x%08x\n", what,
         g_gpu.rd32(kMcuStatus), g_gpu.rd32(kIrqRaw), g_gpu.rd32(kJobIrqRaw), g_gpu.rd32(kMmuIrqRaw),
         g_gpu.rd32(kFaultStatus), g_gpu.rd32(kFaultAddress + 4u), g_gpu.rd32(kFaultAddress));
    for (uint32_t as = 0u; as < kVms; ++as)
        if (g_gpu.rd32(as_reg(as, kAsFault)) != 0u)
            klog("[MALUM-MALI] address space %u: fault 0x%x at 0x%x%08x\n", as,
                 g_gpu.rd32(as_reg(as, kAsFault)), g_gpu.rd32(as_reg(as, kAsFaultAddress) + 4u),
                 g_gpu.rd32(as_reg(as, kAsFaultAddress)));
}

bool power_on(uint32_t mhz) noexcept {
    if (!supply_on(mhz) || !g_gpu.map(kGpuPhys, kGpuSize)) return false;
    const uint32_t id = g_gpu.rd32(kGpuId);
    if (id >> 16 != kMaliG610) {
        klog("[MALUM-MALI] GPU id 0x%x is not a Mali-G610\n", id);
        return false;
    }
    g_gpu.wr32(kIrqMask, 0u);
    g_gpu.wr32(kIrqClear, ~0u);
    g_gpu.wr32(kCommand, kSoftReset);
    if (!wait_ms(100u, [] { return (g_gpu.rd32(kIrqRaw) & kResetDone) != 0u; })) return false;
    g_gpu.wr32(kIrqClear, ~0u);
    const uint32_t l2 = g_gpu.rd32(kL2Present);
    g_gpu.wr32(kL2PowerOn, l2);
    if (!wait_ms(20u, [l2] { return (g_gpu.rd32(kL2Ready) & l2) == l2; })) return false;
    klog("[MALUM-MALI] Mali-G610 (0x%x) is on, shader cores 0x%x, %u MHz\n", id, g_gpu.rd32(kShaderPresent),
         mhz);
    return true;
}

bool load_firmware(const uint8_t *image) noexcept {
    const auto word = [image](uint32_t off) {
        return *reinterpret_cast<const volatile uint32_t *>(image + off);
    };
    const uint32_t end = word(16u);
    if (word(0u) != kFwMagic || image[5] != 0u || end > kFirmwareMax || !take(g->vm[0].root, kPage)) {
        klog("[MALUM-MALI] no usable firmware in memory (0x%x)\n", word(0u));
        return false;
    }
    for (uint32_t off = kFwHeader; off + 4u <= end;) {
        const uint32_t header = word(off), size = header >> 8 & 0xffu;
        if (size < 4u || size % 4u != 0u || size > end - off) return false;
        if ((header & 0xffu) == 0u) { /* a section */
            if (size < 24u) return false;
            const uint32_t flags = word(off + 4u), va = word(off + 8u), va_end = word(off + 12u);
            const uint32_t data = word(off + 16u), data_end = word(off + 20u);
            if (va_end < va || (va | va_end) % kPage != 0u || data_end < data || data % 4u != 0u ||
                data_end > kFirmwareMax || data_end - data > va_end - va)
                return false;
            if ((flags & kFwProtected) == 0u && va_end != va) {
                Block block{};
                if (!take(block, va_end - va)) return false;
                mem_copy(block.va, image + data, data_end - data);
                uint64_t leaf =
                    kLeaf | ((flags & kFwCacheMask) == kFwCached ? kPteInner | kPteCached : kPteOuter);
                if ((flags & kFwWrite) == 0u) leaf |= kPteReadOnly;
                if ((flags & kFwExec) == 0u) leaf |= kPteNoExec;
                if (!map_range(0u, va, block.size, block.pa, leaf)) return false;
                if (va == kSharedVa) g_shared = block;
            }
        }
        off += size;
    }
    return g_shared.va != nullptr;
}

template <typename T> volatile T *shared(uint32_t va) noexcept {
    if (va < kSharedVa || va % 8u != 0u || va - kSharedVa + uint64_t{sizeof(T)} > g_shared.size)
        return nullptr;
    return reinterpret_cast<volatile T *>(g_shared.va + (va - kSharedVa));
}

bool start_mcu() noexcept {
    g_gpu.wr32(kJobIrqMask, 0u);
    g_gpu.wr32(kMmuIrqMask, 0u);
    g_gpu.wr32(kJobIrqClear, ~0u);
    g_gpu.wr32(kMmuIrqClear, ~0u);
    g_gpu.wr32(kMcuControl, 2u); /* start now, and by itself after a reset */
    if (!wait_ms(1000u, [] { return (g_gpu.rd32(kJobIrqRaw) & kJobGlobal) != 0u; })) return false;
    const auto *control = shared<GlobalControl>(kSharedVa);
    const uint32_t version = control->version;
    g_in = shared<GlobalInput>(control->input);
    g_out = shared<GlobalOutput>(control->output);
    klog("[MALUM-MALI] firmware interface %u.%u.%u, %u groups\n", version >> 24, version >> 16 & 0xffu,
         version & 0xffffu, control->groups);
    if (version == 0u || control->groups == 0u || !g_in || !g_out) return false;
    g_in->doorbell_req = g_out->doorbell_ack;
    g_in->core_mask = g_gpu.rd32(kShaderPresent);
    g_in->poweroff_timer = 235u; /* 10 ms in units of 1024 ticks of 24 MHz */
    g_in->progress_timer = 5u * 500u * 1024u;
    constexpr uint32_t kAll = kReqAlloc | kReqPoweroff | kReqProgress | kReqPing;
    g_in->ack_irq_mask = kAll;
    g_in->req = (g_in->req & ~kAll) | (~g_out->ack & kAll);
    dsb_sy();
    g_gpu.wr32(doorbell(0u), 1u);
    return wait_ms(1000u, [] { return ((g_in->req ^ g_out->ack) & kAll) == 0u; });
}

/* A command stream instruction (Mesa's genxml/v10.xml) */
constexpr uint64_t op(uint32_t code, uint32_t reg, uint64_t value) noexcept {
    return static_cast<uint64_t>(code) << 56 | static_cast<uint64_t>(reg) << 48 | value;
}

/* What a slot needs in the MCU's shared range: 0x700000 bytes for each of the 8 */
constexpr uint32_t kSlotVa = 0x04400000u, kSlotStride = 0x700000u, kSuspendOffset = 0x10000u,
                   kProtectOffset = 0x380000u;
static_assert(kSlotVa + kGroups * kSlotStride <= kSharedEnd);

struct SlotView {
    volatile GroupControl *control;
    volatile GroupInput *in;
    volatile GroupOutput *out;
    uint32_t streams_va;
};
struct StreamView {
    volatile StreamControl *control;
    volatile StreamInput *in;
    volatile StreamOutput *out;
};

bool slot_view(uint32_t slot, SlotView &view) noexcept {
    const uint32_t va = kSharedVa + 0x1000u + slot * shared<GlobalControl>(kSharedVa)->group_stride;
    view.control = shared<GroupControl>(va);
    if (!view.control) return false;
    view.in = shared<GroupInput>(view.control->input);
    view.out = shared<GroupOutput>(view.control->output);
    view.streams_va = va + 0x40u;
    return view.in && view.out;
}

bool stream_view(const SlotView &slot, uint32_t queue, StreamView &view) noexcept {
    if (queue >= slot.control->streams) return false;
    view.control = shared<StreamControl>(slot.streams_va + queue * slot.control->stream_stride);
    if (!view.control) return false;
    view.in = shared<StreamInput>(view.control->input);
    view.out = shared<StreamOutput>(view.control->output);
    return view.in && view.out;
}

void ring_slot(uint32_t slot) noexcept {
    g_in->doorbell_req = (g_in->doorbell_req & ~(1u << slot)) | (~g_out->doorbell_ack & 1u << slot);
    dsb_sy();
    g_gpu.wr32(doorbell(0u), 1u);
}

bool slot_prepare(uint32_t index, const SlotView &view) noexcept {
    Slot &slot = g->slot[index];
    const uint32_t va = kSlotVa + index * kSlotStride;
    const uint32_t suspend = view.control->suspend_size, protect = view.control->protected_suspend_size;
    if (!slot.ready) {
        if (suspend == 0u || suspend > kProtectOffset - kSuspendOffset ||
            protect > kSlotStride - kProtectOffset ||
            (!slot.pointers.va && !take(slot.pointers, MALI_MAX_QUEUES * 2u * kPage)) ||
            (!slot.suspend.va && !take(slot.suspend, suspend)) ||
            (protect != 0u && !slot.protect.va && !take(slot.protect, protect)) ||
            !map_range(0u, va, slot.pointers.size, slot.pointers.pa, kLeafData) ||
            !map_range(0u, va + kSuspendOffset, slot.suspend.size, slot.suspend.pa, kLeafData) ||
            (protect != 0u &&
             !map_range(0u, va + kProtectOffset, slot.protect.size, slot.protect.pa, kLeafData)) ||
            !as_flush(0u))
            return false;
        slot.ready = true;
    }
    mem_zero(slot.pointers.va, slot.pointers.size);
    return true;
}

bool group_start(uint32_t index, const mali_group_create &args) noexcept {
    const Group &group = g->group[index];
    SlotView view{};
    if (!slot_view(index, view) || group.queues > view.control->streams || !slot_prepare(index, view))
        return false;
    const uint32_t va = kSlotVa + index * kSlotStride;
    constexpr uint32_t kSet = kStreamIdleSync | kStreamIdleEmpty | kStreamExtractEvent;
    for (uint32_t q = 0u; q < group.queues; ++q) {
        StreamView stream{};
        if (!stream_view(view, q, stream)) return false;
        stream.in->ring = group.sync_va + kUserPage * (q + 1u) + q * kMaxRing;
        stream.in->ring_size = static_cast<uint32_t>(group.queue[q].ring.size);
        stream.in->ring_input = va + 2u * q * kPage;
        stream.in->ring_output = va + (2u * q + 1u) * kPage;
        stream.in->config = (args.queue_priority[q] & 0xfu) | (index + 1u) << 8;
        stream.in->ack_irq_mask = ~0u;
        stream.in->req = (stream.out->ack & kStreamEvents) | kSet | kStateStart;
    }
    view.in->allow_compute = args.compute_core_mask;
    view.in->allow_fragment = args.fragment_core_mask;
    view.in->allow_other = static_cast<uint32_t>(args.tiler_core_mask);
    view.in->endpoint_req = args.max_compute_cores | args.max_fragment_cores << 8 |
                            args.max_tiler_cores << 16 | (args.group_priority & 0xfu) << 28;
    view.in->config = group.vm;
    view.in->suspend = va + kSuspendOffset;
    view.in->protected_suspend = g->slot[index].protect.va ? va + kProtectOffset : 0u;
    view.in->ack_irq_mask = ~0u;
    const uint32_t all = (1u << group.queues) - 1u;
    view.in->doorbell_req = (view.in->doorbell_req & ~all) | (~view.out->doorbell_ack & all);
    dsb_sy();
    const uint32_t wanted = kStateStart | (~view.out->ack & kReqEndpoints);
    view.in->req = (view.in->req & ~(kStateMask | kReqEndpoints)) | wanted;
    ring_slot(index);
    if (!wait_ms(1000u, [&] { return (view.out->ack & (kStateMask | kReqEndpoints)) == wanted; }))
        return false;
    for (uint32_t q = 0u; q < group.queues; ++q) {
        StreamView stream{};
        if (!stream_view(view, q, stream) ||
            !wait_ms(300u, [&] { return (stream.out->ack & kStateMask) == kStateStart; }))
            return false;
    }
    return true;
}

bool group_stop(uint32_t index) noexcept {
    SlotView view{};
    if (!slot_view(index, view)) return false;
    view.in->req = view.in->req & ~kStateMask; /* terminate */
    ring_slot(index);
    const bool stopped = wait_ms(1000u, [&] { return (view.out->ack & kStateMask) == 0u; });
    for (uint32_t q = 0u; q < g->group[index].queues; ++q) {
        StreamView stream{};
        if (stream_view(view, q, stream)) stream.in->req = stream.in->req & ~kStateMask;
    }
    return stopped;
}

/* A slot that does not let go of its group keeps the group's memory: the GPU may still write there. */
void group_free(uint32_t index) noexcept {
    Group &group = g->group[index];
    const bool stopped = group_stop(index);
    const uint64_t span = kUserPage + MALI_MAX_QUEUES * (uint64_t{kUserPage} + kMaxRing);
    if (!stopped || !map_range(group.vm, group.sync_va, span, 0u, 0u) || !as_flush(group.vm)) {
        report("a group did not stop; its slot stays closed");
        g->slot[index].stuck = true;
    } else {
        give(group.sync);
        for (Queue &queue : group.queue)
            give(queue.ring);
    }
    group = {};
}

/* The GPU waits at a page fault until its address space is off. The groups in it are lost, as with Panthor; the
 * address space itself can go on. */
void answer_page_fault(uint32_t as) noexcept {
    if ((g_gpu.rd32(kMmuIrqRaw) & 1u << as) == 0u) return;
    klog("[MALUM-MALI] address space %u: page fault 0x%x at 0x%x%08x\n", as, g_gpu.rd32(as_reg(as, kAsFault)),
         g_gpu.rd32(as_reg(as, kAsFaultAddress) + 4u), g_gpu.rd32(as_reg(as, kAsFaultAddress)));
    bool stopped = as_set(as, 0u, 0u, 1u);
    for (uint32_t i = 0u; i < kGroups; ++i)
        if (g->group[i].owner != 0u && g->group[i].vm == as) {
            g->group[i].fatal = (1u << g->group[i].queues) - 1u;
            stopped = group_stop(i) && stopped;
        }
    g_gpu.wr32(kMmuIrqClear, 1u << as);
    if (!stopped || !as_enable(as)) report("no recovery from a page fault");
}

/* Nobody grows the tiler heap: tell the firmware to go on without, by the client's exception handler. */
void answer_events(uint32_t index) noexcept {
    Group &group = g->group[index];
    SlotView view{};
    uint32_t answered = 0u;
    if (group.fatal == 0u) answer_page_fault(group.vm);
    if (group.fatal != 0u || !slot_view(index, view)) return;
    for (uint32_t q = 0u; q < group.queues; ++q) {
        StreamView stream{};
        if (!stream_view(view, q, stream)) continue;
        const uint32_t events = stream.in->req ^ stream.out->ack;
        if ((events & kStreamFatal) != 0u) group.fatal |= 1u << q;
        if ((events & kStreamTilerOom) != 0u) {
            stream.in->heap_start = 0u;
            stream.in->heap_end = 0u;
            stream.in->req = stream.in->req ^ kStreamTilerOom;
            answered |= 1u << q;
        }
        if ((events & (kStreamFatal | kStreamFault)) != 0u) {
            klog("[MALUM-MALI] group %u queue %u: fault 0x%x (0x%llx), fatal 0x%x (0x%llx)\n", index + 1u, q,
                 stream.out->fault, stream.out->fault_info, stream.out->fatal, stream.out->fatal_info);
            report("command stream error");
            if ((events & kStreamFault) != 0u) stream.in->req = stream.in->req ^ kStreamFault;
        }
    }
    if (answered != 0u) {
        view.in->doorbell_req = view.in->doorbell_req ^ answered;
        ring_slot(index);
    }
}

Vm *vm_for(uintptr_t owner, uint32_t handle) noexcept {
    return handle != 0u && handle < kVms && g->vm[handle].owner == owner ? &g->vm[handle] : nullptr;
}
template <typename T, uint32_t N> T *entry_for(T (&table)[N], uintptr_t owner, uint32_t handle) noexcept {
    return handle != 0u && handle <= N && table[handle - 1u].owner == owner ? &table[handle - 1u] : nullptr;
}

void bo_close(Bo &bo) noexcept {
    if (bo.mapped == 0u) {
        bo_free(bo);
    } else {
        bo.closed = true;
        bo.owner = kKernelOwner;
    }
}

void heap_free(Heap &heap) noexcept {
    Vm &vm = g->vm[heap.vm];
    for (uint32_t i = 0u; i < heap.chunk_count; ++i) {
        Bo &bo = g->bo[heap.chunks[i] - 1u];
        bo.closed = true;
        (void)map_range(heap.vm, heap.first_va + i * heap.chunk_stride, bo.size, 0u, 0u);
    }
    (void)flush_and_sweep(heap.vm);
    vm.heaps &= ~(1ULL << heap.slot);
    heap = {};
}

/* Its groups are gone. */
void vm_free(uint32_t as) noexcept {
    Vm &vm = g->vm[as];
    for (Heap &heap : g->heap)
        if (heap.owner != 0u && heap.vm == as) heap_free(heap);
    (void)map_range(as, 0u, 1ULL << 48, 0u, 0u);
    /* Without its address space switched off the GPU might still walk the tables. */
    if (flush_and_sweep(as) && as_set(as, 0u, 0u, 1u)) {
        give(vm.heap_contexts);
        free_tables(vm.root);
        vm = {};
    } else {
        report("an address space did not stop");
        vm.owner = kKernelOwner;
    }
}

} // namespace

IOReturn dev_query(mali_dev_info &info) noexcept {
    const auto pair = [](uint32_t off) {
        return g_gpu.rd32(off) | static_cast<uint64_t>(g_gpu.rd32(off + 4u)) << 32;
    };
    const auto *control = shared<GlobalControl>(kSharedVa);
    SlotView slot{};
    StreamView stream{};
    if (!slot_view(0u, slot) || !stream_view(slot, 0u, stream)) return kIOReturnNotReady;
    info = {};
    info.gpu_id = g_gpu.rd32(kGpuId);
    info.gpu_rev = g_gpu.rd32(0x280u);
    info.csf_id = g_gpu.rd32(0x1cu);
    info.l2_features = g_gpu.rd32(0x4u);
    info.tiler_features = g_gpu.rd32(0xcu);
    info.mem_features = g_gpu.rd32(0x10u);
    info.mmu_features = g_gpu.rd32(kMmuFeatures);
    info.thread_features = g_gpu.rd32(0xacu);
    info.max_threads = g_gpu.rd32(0xa0u);
    info.thread_max_workgroup_size = g_gpu.rd32(0xa4u);
    info.thread_max_barrier_size = g_gpu.rd32(0xa8u);
    info.coherency_features = g_gpu.rd32(0x300u);
    for (uint32_t i = 0u; i < 4u; ++i)
        info.texture_features[i] = g_gpu.rd32(0xb0u + 4u * i);
    info.as_present = g_gpu.rd32(kAsPresent);
    info.core_features = g_gpu.rd32(0x8u);
    info.shader_present = pair(kShaderPresent);
    info.l2_present = pair(kL2Present);
    info.tiler_present = pair(kTilerPresent);
    info.csg_slot_count = control->groups;
    info.cs_slot_count = slot.control->streams;
    info.cs_reg_count = (stream.control->features & 0xffu) + 1u;
    info.scoreboard_slot_count = stream.control->features >> 8 & 0xffu;
    info.unpreserved_cs_reg_count = 4u;
    info.fw_version = control->version;
    return kIOReturnSuccess;
}

IOReturn vm_create(uintptr_t owner, mali_vm &args) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    if (args.user_va_range == 0u) args.user_va_range = kMaxUserRange;
    if (args.user_va_range > kMaxUserRange || args.user_va_range % kPage != 0u) return kIOReturnBadArgument;
    for (uint32_t as = 1u; as < kVms; ++as) {
        Vm &vm = g->vm[as];
        if (vm.owner != 0u || (g_gpu.rd32(kAsPresent) >> as & 1u) == 0u) continue;
        if (!take(vm.root, kPage)) return kIOReturnNoMemory;
        if (!take(vm.heap_contexts, kPage) || !as_enable(as)) {
            give(vm.heap_contexts);
            give(vm.root);
            return kIOReturnNoMemory;
        }
        vm.owner = owner;
        vm.user_range = args.user_va_range;
        vm.heap_contexts_va = round_up(vm.user_range, kBlock);
        vm.next_va = vm.heap_contexts_va + kBlock;
        if (!map_range(as, vm.heap_contexts_va, kPage, vm.heap_contexts.pa, kLeafGpuCached) ||
            !as_flush(as)) {
            vm_free(as);
            return kIOReturnNoMemory;
        }
        args.handle = as;
        return kIOReturnSuccess;
    }
    return kIOReturnNoMemory;
}

IOReturn vm_destroy(uintptr_t owner, uint32_t handle) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    if (!vm_for(owner, handle)) return kIOReturnNotFound;
    for (const Group &group : g->group)
        if (group.owner != 0u && group.vm == handle) return kIOReturnBusy;
    vm_free(handle);
    return kIOReturnSuccess;
}

IOReturn bo_create(uintptr_t owner, mali_bo &args) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    args.handle = bo_alloc(owner, args.size, 0u);
    if (args.handle == 0u) return kIOReturnNoMemory;
    args.size = g->bo[args.handle - 1u].size;
    return kIOReturnSuccess;
}

IOReturn bo_destroy(uintptr_t owner, uint32_t handle) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    Bo *bo = entry_for(g->bo, owner, handle);
    if (!bo) return kIOReturnNotFound;
    bo_close(*bo);
    return kIOReturnSuccess;
}

IOReturn vm_bind(uintptr_t owner, const mali_vm_bind &args) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    const Vm *vm = vm_for(owner, args.vm);
    if (!vm) return kIOReturnNotFound;
    if (args.size == 0u || (args.size | args.va | args.bo_offset) % kPage != 0u ||
        args.va >= vm->user_range || args.size > vm->user_range - args.va)
        return kIOReturnBadArgument;
    uint64_t pa = 0u, leaf = 0u;
    if (args.bo != 0u) {
        const Bo *bo = entry_for(g->bo, owner, args.bo);
        if (!bo) return kIOReturnNotFound;
        if (args.bo_offset > bo->size || args.size > bo->size - args.bo_offset) return kIOReturnBadArgument;
        pa = bo->pa + args.bo_offset;
        leaf = (args.flags & MALI_BIND_UNCACHED) != 0u ? kLeafData : kLeafGpuCached;
        if ((args.flags & MALI_BIND_READONLY) != 0u) leaf |= kPteReadOnly;
        if ((args.flags & MALI_BIND_NOEXEC) == 0u) leaf &= ~kPteNoExec;
    }
    const bool mapped = map_range(args.vm, args.va, args.size, pa, leaf);
    if (!mapped) (void)map_range(args.vm, args.va, args.size, 0u, 0u);
    if (!flush_and_sweep(args.vm)) return kIOReturnIOError;
    return mapped ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn group_create(uintptr_t owner, const mali_group_create &args, uint32_t &handle) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    Vm *vm = vm_for(owner, args.vm);
    if (!vm) return kIOReturnNotFound;
    if (args.queue_count == 0u || args.queue_count > MALI_MAX_QUEUES) return kIOReturnBadArgument;
    for (uint32_t q = 0u; q < args.queue_count; ++q)
        if (args.ring_size[q] < kPage || args.ring_size[q] > kMaxRing ||
            (args.ring_size[q] & (args.ring_size[q] - 1u)) != 0u)
            return kIOReturnBadArgument;
    const uint32_t slots = shared<GlobalControl>(kSharedVa)->groups;
    uint32_t index = 0u;
    while (index < kGroups && index < slots && (g->group[index].owner != 0u || g->slot[index].stuck))
        ++index;
    if (index == kGroups || index >= slots) return kIOReturnNoMemory;
    Group &group = g->group[index];
    group.owner = owner;
    group.vm = args.vm;
    group.queues = args.queue_count;
    group.sync_va = vm->next_va;
    vm->next_va += kUserPage + MALI_MAX_QUEUES * (uint64_t{kUserPage} + kMaxRing);
    bool ok = take(group.sync, kUserPage, kUserPage) &&
              map_range(args.vm, group.sync_va, kUserPage, group.sync.pa, kLeafData);
    for (uint32_t q = 0u; ok && q < group.queues; ++q)
        ok = take(group.queue[q].ring, args.ring_size[q]) &&
             map_range(args.vm, group.sync_va + kUserPage * (q + 1u) + q * kMaxRing, args.ring_size[q],
                       group.queue[q].ring.pa, kLeafData);
    if (!ok || !as_flush(args.vm) || !group_start(index, args)) {
        report("a group did not start");
        group_free(index);
        return kIOReturnNoMemory;
    }
    handle = index + 1u;
    return kIOReturnSuccess;
}

IOReturn group_destroy(uintptr_t owner, uint32_t handle) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    if (!entry_for(g->group, owner, handle)) return kIOReturnNotFound;
    group_free(handle - 1u);
    return kIOReturnSuccess;
}

IOReturn group_state(uintptr_t owner, uint32_t handle, uint32_t &fatal_queues) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    if (!entry_for(g->group, owner, handle)) return kIOReturnNotFound;
    answer_events(handle - 1u);
    fatal_queues = g->group[handle - 1u].fatal;
    return kIOReturnSuccess;
}

/* Panthor's job: flush the caches, call the client's stream, wait for all of it, count the job. */
IOReturn group_submit(uintptr_t owner, const mali_group_submit &args, uint64_t &seqno) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    Group *group = entry_for(g->group, owner, args.group);
    if (!group) return kIOReturnNotFound;
    if (args.queue >= group->queues || args.cs_va >> 48 != 0u || args.cs_va % 8u != 0u ||
        args.cs_size % 8u != 0u)
        return kIOReturnBadArgument;
    if ((group->fatal >> args.queue & 1u) != 0u) return kIOReturnAborted;
    const uint32_t index = args.group - 1u;
    SlotView view{};
    StreamView stream{};
    if (!slot_view(index, view) || !stream_view(view, args.queue, stream)) return kIOReturnIOError;
    Queue &queue = group->queue[args.queue];
    auto *input = reinterpret_cast<volatile uint64_t *>(g->slot[index].pointers.va + 2u * args.queue * kPage);
    const auto *extract = input + kPage / 8u;
    constexpr uint32_t kWords = 16u; /* a job is padded to two cache lines */
    /* The firmware may read the new insert with the extract of the job before. It takes more than a full ring
     * between them for a configuration fault, so a job's space stays free. */
    if (queue.insert + 2u * kWords * 8u - *extract > queue.ring.size) return kIOReturnBusy;
    const uint32_t features = stream.control->features;
    const uint32_t address = (features & 0xffu) + 1u - 4u, value = address + 2u;
    const uint64_t all_slots = (1ULL << (features >> 8 & 0xffu)) - 1u;
    const uint64_t job[kWords] = {
        op(2u, value, args.latest_flush),
        op(36u, 0u, static_cast<uint64_t>(value) << 40 | 0x233u),
        op(1u, address, args.cs_va),
        op(2u, value, args.cs_size),
        op(3u, 0u, 1u << 16),
        op(32u, 0u, static_cast<uint64_t>(address) << 40 | static_cast<uint64_t>(value) << 32),
        op(1u, address, group->sync_va + 16u * args.queue),
        op(1u, value, 1u),
        op(3u, 0u, all_slots << 16),
        op(51u, 0u, static_cast<uint64_t>(address) << 40 | static_cast<uint64_t>(value) << 32 | 1u),
        op(47u, 0u, 0u),
    };
    auto *ring =
        reinterpret_cast<volatile uint64_t *>(queue.ring.va + (queue.insert & (queue.ring.size - 1u)));
    for (uint32_t i = 0u; i < kWords; ++i)
        ring[i] = job[i];
    queue.insert += sizeof(job);
    seqno = ++queue.seqno;
    input[1] = *extract;
    dsb_sy();
    input[0] = queue.insert;
    dsb_sy();
    g_gpu.wr32(doorbell(index + 1u), 1u);
    return kIOReturnSuccess;
}

/* Chunks are chained newest first; each begins with the address of the next one and its size in pages. */
IOReturn heap_create(uintptr_t owner, const mali_heap_create &args, mali_heap &out) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    Vm *vm = vm_for(owner, args.vm);
    if (!vm) return kIOReturnNotFound;
    if (args.initial_chunk_count == 0u || args.initial_chunk_count > 64u || args.chunk_size < 0x20000u ||
        args.chunk_size > 0x800000u || (args.chunk_size & (args.chunk_size - 1u)) != 0u)
        return kIOReturnBadArgument;
    uint32_t index = 0u, slot = 0u;
    while (index < kHeaps && g->heap[index].owner != 0u)
        ++index;
    while (slot < 64u && (vm->heaps >> slot & 1u) != 0u)
        ++slot;
    if (index == kHeaps || slot == 64u) return kIOReturnNoMemory;
    Heap &heap = g->heap[index];
    heap.owner = owner;
    heap.vm = args.vm;
    heap.slot = slot;
    heap.chunk_stride = round_up(args.chunk_size, kBlock);
    heap.first_va = round_up(vm->next_va, kBlock);
    vm->next_va = heap.first_va + args.initial_chunk_count * heap.chunk_stride + kBlock;
    vm->heaps |= 1ULL << slot;
    uint64_t newest = 0u;
    for (uint32_t i = 0u; i < args.initial_chunk_count; ++i) {
        const uint64_t link = newest != 0u ? newest | args.chunk_size >> 12 : 0u;
        const uint32_t chunk = bo_alloc(kKernelOwner, args.chunk_size, link);
        if (chunk != 0u) heap.chunks[heap.chunk_count++] = chunk;
        newest = heap.first_va + i * heap.chunk_stride;
        if (chunk == 0u ||
            !map_range(args.vm, newest, args.chunk_size, g->bo[chunk - 1u].pa, kLeafGpuCached)) {
            heap_free(heap);
            return kIOReturnNoMemory;
        }
    }
    mem_zero(vm->heap_contexts.va + slot * kHeapContextSize, kHeapContextSize);
    if (!as_flush(args.vm)) {
        heap_free(heap);
        return kIOReturnIOError;
    }
    out = {index + 1u, 0u, vm->heap_contexts_va + slot * kHeapContextSize, newest};
    return kIOReturnSuccess;
}

IOReturn heap_destroy(uintptr_t owner, uint32_t handle) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    Heap *heap = entry_for(g->heap, owner, handle);
    if (!heap) return kIOReturnNotFound;
    heap_free(*heap);
    return kIOReturnSuccess;
}

IOMemoryDescriptor *retain_memory(uintptr_t owner, uint32_t type) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    if ((type & MALI_MAP_SYNC) != 0u) {
        const Group *group = entry_for(g->group, owner, type & ~MALI_MAP_SYNC);
        return group ? kpi_IOMemoryDescriptor_withPhysicalAddress(group->sync.pa, group->sync.size,
                                                                  kIODirectionInOut)
                     : nullptr;
    }
    const Bo *bo = entry_for(g->bo, owner, type);
    if (!bo) return nullptr;
    kpi_OSObject_retain(reinterpret_cast<const OSObject *>(bo->md));
    return bo->md;
}

void release_owner(uintptr_t owner) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    for (uint32_t i = 0u; i < kGroups; ++i)
        if (g->group[i].owner == owner) group_free(i);
    for (uint32_t as = 1u; as < kVms; ++as)
        if (g->vm[as].owner == owner) vm_free(as);
    for (Bo &bo : g->bo)
        if (bo.owner == owner) bo_close(bo);
}

bool start(uint64_t memory, uint64_t pool, uint64_t pool_size, uint32_t mhz) noexcept {
    if (memory % kBlock != 0u || memory + kMemorySize > 0xe0000000ULL || pool % kBlock != 0u ||
        pool_size < kBlock || pool_size > 1ULL << 36 || pool >= 1ULL << 40 ||
        !g_kernel.map(memory, kMemorySize)) {
        klog("[MALUM-MALI] malum_mali_mem=0x%llx, malum_mali_pool=0x%llx + 0x%llx: not usable\n", memory,
             pool, pool_size);
        return false;
    }
    /* The bootloader wrote here through its caches. */
    cpu_cache_clean_inv(const_cast<uint8_t *>(g_kernel.raw()), kMemorySize);
    g_lock = kpi_IOLockAlloc();
    g = static_cast<State *>(kpi_IOMallocData(sizeof(State)));
    if (!g_lock || !g || !pool_init(g_kernel_pool, memory + kFirmwareMax, memory + kMemorySize) ||
        !pool_init(g_bo_pool, pool, pool + pool_size))
        return false;
    kpi_bzero(g, sizeof(State));
    if (!power_on(mhz)) {
        klog("[MALUM-MALI] the GPU did not come on\n");
        return false;
    }
    if (!load_firmware(const_cast<const uint8_t *>(g_kernel.raw())) || !as_enable(0u) || !start_mcu()) {
        report("the firmware did not start");
        return false;
    }
    return true;
}

} // namespace ravyn::mali
