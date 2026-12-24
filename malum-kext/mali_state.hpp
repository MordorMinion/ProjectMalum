#pragma once
/* What mali_rk3588.cpp keeps for its clients */

#include <stddef.h>
#include <stdint.h>

#include "mali_surface.hpp"
#include "mali_uapi.h"
#include "vma2_kpi.hpp"

namespace malum::mali {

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
    uint32_t import; /* 1 + index in State::import, 0 for a piece of the pool */
};
struct Import {
    Surface surface;
    uint32_t vm; /* where it is mapped, while Bo::mapped is not 0 */
    uint64_t va;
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

constexpr uint32_t kBos = 4096u, kVms = 8u, kGroups = 8u, kHeaps = 16u, kImports = 32u;

struct State {
    Bo bo[kBos];
    Import import[kImports];
    Vm vm[kVms]; /* the index is the hardware address space; 0 is the MCU's */
    Heap heap[kHeaps];
    Group group[kGroups];
    Slot slot[kGroups];
};

} // namespace malum::mali
