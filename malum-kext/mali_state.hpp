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
    uint32_t bo; /* 1 + its index, 0: free entry */
    uint32_t vm; /* where it is mapped, while Bo::mapped is not 0 */
    uint64_t va;
};
struct Vm {
    uintptr_t owner;
    int32_t pid;   /* the client's process, for messages */
    uint32_t as;   /* the hardware address space it has now, 0 for none (and for the MCU's, vm[0]) */
    uint64_t used; /* State::clock at its last use */
    Block root, heap_contexts;
    uint64_t user_range, next_va, heap_contexts_va;
    uint64_t heaps;                /* used slots of heap_contexts */
    uint64_t changed, changed_end; /* addresses whose table entries the GPU may still have in its old form */
};
constexpr uint32_t kHeapChunks = 256u;
struct Heap {
    uintptr_t owner;
    uint32_t vm, slot, max_chunks, chunk_size, chunk_count, chunks[kHeapChunks];
    uint64_t first_va, chunk_stride;
};
struct Queue {
    Block ring;
    uint64_t insert, seqno;
};
/* What the firmware was told when a job had filled its heap; for report_stuck() */
struct HeapAnswer {
    uint32_t started, tiled, rendered, chunks; /* pictures, and the chunks it was given */
    uint64_t at;
};
struct Group {
    uintptr_t owner;
    uint32_t vm, queues;
    uint32_t fatal; /* queues that will not run again */
    uint32_t slot;  /* 1 + the firmware's slot it has now, 0: parked, or not started yet */
    bool parked, privileged;
    uint64_t used;          /* State::clock at its last use */
    uint64_t since;         /* when it got its slot, in microseconds */
    uint64_t seen, seen_at; /* the jobs done when last looked at, and since when */
    uint32_t answers;
    HeapAnswer answer[4]; /* the last ones */
    mali_group_create args;
    Block sync;
    uint64_t sync_va;
    Queue queue[MALI_MAX_QUEUES];
};
/* What the entry of a group keeps in the MCU's address space, made at its first use */
struct Place {
    Block pointers, suspend, protect;
    Block sync; /* the job counters of its groups */
    bool ready, stuck;
};

/* The hardware has 8 address spaces, of which the MCU has one, and the firmware 8 slots for groups. Programs may have more:
 * who needs one takes that of a group that is idle, whose state the firmware saves. */
constexpr uint32_t kBos = 32768u, kVms = 136u, kGroups = 128u, kHeaps = 136u, kImports = 16384u;
constexpr uint32_t kSpaces = 8u, kSlots = 8u;
constexpr uint64_t kSpare =
    256u << 20; /* of the memory for buffers: not for heaps that grow, see may_have() */

struct State {
    Bo bo[kBos];
    Import import[kImports];
    Vm vm[kVms]; /* 0 is the MCU's */
    Heap heap[kHeaps];
    Group group[kGroups];
    Place place[kGroups];           /* by the group's index */
    uint32_t space[kSpaces];        /* the Vm that has it, 0: free */
    uint32_t slot[kSlots];          /* 1 + the Group that has it, 0: free */
    uint32_t stuck_slots;           /* the firmware did not give these back */
    uint32_t closed;                /* how many buffers wait for sweep() */
    uint32_t next_bo;               /* where to look for a free entry first */
    uint32_t imports;               /* after the last entry of `import` that was ever used */
    uint64_t borrowed, borrow_most; /* bytes of macOS's memory in buffers, and how many there may be */
    uint64_t clock;
};

} // namespace malum::mali
