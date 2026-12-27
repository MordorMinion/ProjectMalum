/* Mali-G610 (Valhall, command stream front end) of the RK3588 for macOS 27.2.1 (vma2).
 *
 * Turns the GPU on, loads Arm's firmware into the GPU's microcontroller (MCU), and gives clients buffers, address
 * spaces, command queues and tiler heaps (the calls of mali_uapi.h; the user client is mali_service.cpp).
 *
 * GPU memory comes from RAM that macOS does not use, so a buffer is one contiguous piece; only the IOSurfaces of
 * mali_surface.cpp are macOS' own memory. There are no interrupts: clients watch the job counters, and while they wait they
 * ask for a look at their groups, which is when a full tiler heap gets another chunk.
 *
 * Sequences and tables are ported from Mali.cpp of https://github.com/Ken-u/Mali at 7167b67 (BSD-2-Clause-Patent, see
 * THIRD_PARTY_NOTICES.md), which follows Linux' Panthor driver. The firmware is Arm's arch10.8/mali_csffw.bin from
 * linux-firmware; the bootloader loads it, it is not part of this kernel. */

#include "mali_rk3588.hpp"
#include "mali_csf_abi.hpp"
#include "mali_memory.hpp"
#include "mali_regs.hpp"
#include "mali_state.hpp"
#include "mali_surface.hpp"
#include "mali_turns.hpp"
#include "mali_uapi.h"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace malum::mali {

namespace {

using platform::dsb_sy;

constexpr uint64_t kGpuPhys = 0xfb000000u;
constexpr size_t kGpuSize = 0x200000u;
constexpr size_t kMemorySize = 64u << 20; /* firmware, tables, rings: mapped here all the time */

constexpr uint32_t kFwMagic = 0xc3f13a6eu, kFwHeader = 20u;
constexpr uint32_t kFwWrite = 1u << 1, kFwExec = 1u << 2, kFwCacheMask = 3u << 3, kFwCached = 1u << 3,
                   kFwProtected = 1u << 5;
constexpr uint32_t kSharedVa = 0x04000000u, kSharedEnd = 0x08000000u;

constexpr uint32_t kSliceMs = 10u; /* how long a group may work while others have no place */
constexpr uint32_t kMaxRing = 0x40000u;
constexpr uint64_t kMaxUserRange = 1ULL << 47;

IOLock *g_lock = nullptr;
uint32_t g_work = 0u; /* attend() sleeps on its address */
Turns g_turns;
Block g_shared{};
volatile GlobalInput *g_in = nullptr;
volatile GlobalOutput *g_out = nullptr;

void report(const char *what) noexcept {
    klog("[MALUM-MALI] %s: MCU %u, irq gpu 0x%x job 0x%x mmu 0x%x, GPU fault 0x%x at 0x%x%08x\n", what,
         g_gpu.rd32(kMcuStatus), g_gpu.rd32(kIrqRaw), g_gpu.rd32(kJobIrqRaw), g_gpu.rd32(kMmuIrqRaw),
         g_gpu.rd32(kFaultStatus), g_gpu.rd32(kFaultAddress + 4u), g_gpu.rd32(kFaultAddress));
    for (uint32_t as = 0u; as < kSpaces; ++as)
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

/* What a group needs in the MCU's shared range */
constexpr uint32_t kPlaceVa = 0x04400000u, kPlaceStride = 0x30000u, kSuspendOffset = 0x10000u,
                   kProtectOffset = 0x20000u;
static_assert(kPlaceVa + kGroups * kPlaceStride <= kSharedEnd);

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

void ring_slots(uint32_t slots) noexcept {
    g_in->doorbell_req = (g_in->doorbell_req & ~slots) | (~g_out->doorbell_ack & slots);
    dsb_sy();
    g_gpu.wr32(doorbell(0u), 1u);
}
void ring_slot(uint32_t slot) noexcept {
    ring_slots(1u << slot);
}

bool place_prepare(uint32_t index, const SlotView &view) noexcept {
    Place &place = g->place[index];
    const uint32_t va = kPlaceVa + index * kPlaceStride;
    const uint32_t suspend = view.control->suspend_size, protect = view.control->protected_suspend_size;
    if (!place.ready) {
        if (suspend == 0u || suspend > kProtectOffset - kSuspendOffset ||
            protect > kPlaceStride - kProtectOffset ||
            (!place.pointers.va && !take(place.pointers, MALI_MAX_QUEUES * 2u * kPage)) ||
            (!place.suspend.va && !take(place.suspend, suspend)) ||
            (protect != 0u && !place.protect.va && !take(place.protect, protect)) ||
            !map_range(0u, va, place.pointers.size, place.pointers.pa, kLeafData) ||
            !map_range(0u, va + kSuspendOffset, place.suspend.size, place.suspend.pa, kLeafData) ||
            (protect != 0u &&
             !map_range(0u, va + kProtectOffset, place.protect.size, place.protect.pa, kLeafData)) ||
            !vm_flush(0u))
            return false;
        place.ready = true;
    }
    mem_zero(place.pointers.va, place.pointers.size);
    return true;
}

volatile uint64_t *queue_input(uint32_t index, uint32_t queue) noexcept {
    return reinterpret_cast<volatile uint64_t *>(g->place[index].pointers.va + 2u * queue * kPage);
}
const volatile uint64_t *queue_output(uint32_t index, uint32_t queue) noexcept {
    return queue_input(index, queue) + kPage / 8u;
}

/* All jobs are done. Their counters are the client's, too, but it cannot write them. */
bool group_idle(const Group &group) noexcept {
    const auto *done = reinterpret_cast<const volatile uint64_t *>(group.sync.va);
    for (uint32_t q = 0u; q < group.queues; ++q)
        if (done[2u * q] < group.queue[q].seqno) return false;
    return true;
}

/* Start a group in a slot of the firmware, or go on with one that was parked. Its address space is on. */
bool group_start(uint32_t index, uint32_t slot) noexcept {
    const Group &group = g->group[index];
    const mali_group_create &args = group.args;
    SlotView view{};
    if (!slot_view(slot, view) || group.queues > view.control->streams) return false;
    const uint32_t va = kPlaceVa + index * kPlaceStride;
    constexpr uint32_t kSet = kStreamIdleSync | kStreamIdleEmpty | kStreamExtractEvent;
    for (uint32_t q = 0u; q < group.queues; ++q) {
        StreamView stream{};
        if (!stream_view(view, q, stream)) return false;
        queue_input(index, q)[1] = *queue_output(index, q);
        stream.in->ring = group.sync_va + kUserPage * (q + 1u) + q * kMaxRing;
        stream.in->ring_size = static_cast<uint32_t>(group.queue[q].ring.size);
        stream.in->ring_input = va + 2u * q * kPage;
        stream.in->ring_output = va + (2u * q + 1u) * kPage;
        stream.in->config = (args.queue_priority[q] & 0xfu) | (slot + 1u) << 8;
        stream.in->ack_irq_mask = ~0u;
        /* The next line also answers what the slot's last group asked for: with no memory, not with a chunk of that group.
         * One that was parked while it waited asks again. */
        stream.in->heap_start = 0u;
        stream.in->heap_end = 0u;
        stream.in->req = (stream.out->ack & kStreamEvents) | kSet | kStateStart;
    }
    view.in->allow_compute = args.compute_core_mask;
    view.in->allow_fragment = args.fragment_core_mask;
    view.in->allow_other = static_cast<uint32_t>(args.tiler_core_mask);
    view.in->endpoint_req = args.max_compute_cores | args.max_fragment_cores << 8 |
                            args.max_tiler_cores << 16 | uint32_t{g_turns.priority[slot]} << 28;
    view.in->config = g->vm[group.vm].as;
    view.in->suspend = va + kSuspendOffset;
    view.in->protected_suspend = g->place[index].protect.va ? va + kProtectOffset : 0u;
    view.in->ack_irq_mask = ~0u;
    const uint32_t all = (1u << group.queues) - 1u;
    view.in->doorbell_req = (view.in->doorbell_req & ~all) | (~view.out->doorbell_ack & all);
    dsb_sy();
    const uint32_t wanted = (group.parked ? kStateResume : kStateStart) | (~view.out->ack & kReqEndpoints);
    view.in->req = (view.in->req & ~(kStateMask | kReqEndpoints)) | wanted;
    ring_slot(slot);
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

/* Take the group out of its slot: for good, or parked with its state saved. A slot that does not let go is lost, and what the
 * GPU may still write to stays with it. */
bool group_off(uint32_t index, bool park) noexcept {
    Group &group = g->group[index];
    if (group.slot == 0u) return !g->place[index].stuck;
    const uint32_t slot = group.slot - 1u, wanted = park ? kStateSuspend : 0u;
    SlotView view{};
    bool off = slot_view(slot, view);
    if (off) {
        view.in->req = (view.in->req & ~kStateMask) | wanted;
        ring_slot(slot);
        off = wait_ms(1000u, [&] { return (view.out->ack & kStateMask) == wanted; });
        for (uint32_t q = 0u; q < group.queues; ++q) {
            StreamView stream{};
            if (stream_view(view, q, stream)) stream.in->req = stream.in->req & ~kStateMask;
        }
    }
    group.slot = 0u;
    group.parked = park;
    if (off) {
        g->slot[slot] = 0u;
        return true;
    }
    report("a group did not stop; its slot stays closed");
    g->stuck_slots |= 1u << slot;
    g->place[index].stuck = true;
    group.fatal = (1u << group.queues) - 1u;
    return false;
}

/* The group that can best do without its slot: one that is idle, and of these the one that was used least recently. With
 * `busy` also one that is not, if it has had its slot for a while. kGroups: none */
uint32_t group_to_park(bool busy) noexcept {
    uint32_t best = kGroups;
    for (uint32_t slot = 1u; slot < kSlots; ++slot) { /* the first is the desktop's */
        const uint32_t index = g->slot[slot] - 1u;
        if (g->slot[slot] == 0u || (g->stuck_slots >> slot & 1u) != 0u) continue;
        const Group &group = g->group[index];
        const bool had_its_turn = busy && now_usec() - group.since >= kSliceMs * 1000u;
        if ((had_its_turn || group_idle(group)) && (best == kGroups || group.used < g->group[best].used))
            best = index;
    }
    return best;
}

/* A hardware address space for a Vm: a free one, or that of the one used least recently, whose groups are parked. */
bool vm_on(uint32_t vm) noexcept {
    g->vm[vm].used = ++g->clock;
    if (g->vm[vm].as != 0u) return true;
    const uint32_t present = g_gpu.rd32(kAsPresent);
    uint32_t space = 0u;
    for (uint32_t as = 1u; as < kSpaces && space == 0u; ++as)
        if (g->space[as] == 0u && (present >> as & 1u) != 0u) space = as;
    if (space == 0u) {
        uint32_t victim = 0u;
        for (uint32_t as = 1u; as < kSpaces; ++as) {
            const uint32_t other = g->space[as];
            bool keep = other == 0u || g->vm[other].owner == kKernelOwner;
            for (const Group &group : g->group)
                keep |= group.owner != 0u && group.vm == other && group.slot != 0u &&
                        (group.privileged || !group_idle(group));
            if (!keep && (victim == 0u || g->vm[other].used < g->vm[victim].used)) victim = other;
        }
        if (victim == 0u) return false;
        for (uint32_t i = 0u; i < kGroups; ++i)
            if (g->group[i].owner != 0u && g->group[i].vm == victim && !group_off(i, true)) return false;
        space = g->vm[victim].as;
        if (!vm_off(victim)) return false;
    }
    if (!as_enable(space, vm)) return false;
    g->space[space] = vm;
    g->vm[vm].as = space;
    return true;
}

/* A slot and an address space for a group that has a job. False when all are busy: the client asks again. With `wait` it gives
 * the others some time to finish first. */
bool group_on(uint32_t index, bool wait) noexcept {
    Group &group = g->group[index];
    group.used = ++g->clock;
    g->vm[group.vm].used = g->clock;
    if (group.slot != 0u) return true;
    const uint32_t slots = shared<GlobalControl>(kSharedVa)->groups;
    const auto free_slot = [&]() noexcept {
        for (uint32_t slot = group.privileged ? 0u : 1u; slot < kSlots && slot < slots; ++slot)
            if (g->slot[slot] == 0u && (g->stuck_slots >> slot & 1u) == 0u) return slot;
        return kSlots;
    };
    if (free_slot() == kSlots) {
        uint32_t other = group_to_park(false);
        /* All are at work. After a while one of them has to pause. */
        for (uint32_t ms = 0u; wait && other == kGroups && ms < 2u * kSliceMs; ++ms) {
            kpi_IOSleep(1u);
            other = group_to_park(false);
        }
        if (other == kGroups) other = group_to_park(true);
        if (other == kGroups || !group_off(other, true)) return false;
    }
    const uint32_t slot = free_slot();
    if (slot == kSlots || !vm_on(group.vm)) return false;
    g->slot[slot] = index + 1u;
    group.slot = slot + 1u;
    group.since = now_usec();
    if (group_start(index, slot)) return true;
    report("a group did not start");
    (void)group_off(index, false);
    group.fatal = (1u << group.queues) - 1u;
    return false;
}

void group_free(uint32_t index) noexcept {
    Group &group = g->group[index];
    const uint64_t span = kUserPage + MALI_MAX_QUEUES * (uint64_t{kUserPage} + kMaxRing);
    if (group_off(index, false) && map_range(group.vm, group.sync_va, span, 0u, 0u) && vm_flush(group.vm)) {
        for (Queue &queue : group.queue)
            give(queue.ring);
    } else {
        g->place[index].stuck = true;
    }
    group = {};
}

/* The GPU waits at a page fault until its address space is off. The groups in it are lost, as with Panthor; the
 * address space itself can go on. */
void answer_page_fault(uint32_t vm) noexcept {
    const uint32_t as = g->vm[vm].as;
    if (as == 0u || (g_gpu.rd32(kMmuIrqRaw) & 1u << as) == 0u) return;
    klog("[MALUM-MALI] address space %u: page fault 0x%x at 0x%x%08x\n", as, g_gpu.rd32(as_reg(as, kAsFault)),
         g_gpu.rd32(as_reg(as, kAsFaultAddress) + 4u), g_gpu.rd32(as_reg(as, kAsFaultAddress)));
    bool stopped = as_set(as, 0u, 0u, 1u);
    for (uint32_t i = 0u; i < kGroups; ++i)
        if (g->group[i].owner != 0u && g->group[i].vm == vm) {
            g->group[i].fatal = (1u << g->group[i].queues) - 1u;
            stopped = group_off(i, false) && stopped;
        }
    g_gpu.wr32(kMmuIrqClear, 1u << as);
    if (!stopped || !as_enable(as, vm)) report("no recovery from a page fault");
}

/* What the firmware asks of the driver for this group: memory for a full tiler heap, and to take note of faults */
void answer_events(uint32_t index) noexcept {
    Group &group = g->group[index];
    SlotView view{};
    uint32_t answered = 0u;
    if (group.fatal == 0u) answer_page_fault(group.vm);
    if (group.fatal != 0u || group.slot == 0u || !slot_view(group.slot - 1u, view)) return;
    for (uint32_t q = 0u; q < group.queues; ++q) {
        StreamView stream{};
        if (!stream_view(view, q, stream)) continue;
        const uint32_t events = stream.in->req ^ stream.out->ack;
        if ((events & kStreamFatal) != 0u) group.fatal |= 1u << q;
        if ((events & kStreamTilerOom) != 0u) {
            HeapAnswer &answer = group.answer[group.answers++ % 4u];
            answer = {stream.out->heap_vt_start, stream.out->heap_vt_end, stream.out->heap_frag_end, 0u,
                      now_usec()};
            uint64_t first, last;
            heap_grow(group.vm, answer, stream.out->heap_address, first, last);
            stream.in->heap_start = first;
            stream.in->heap_end = last;
            stream.in->req = (stream.in->req & ~kStreamTilerOom) | (stream.out->ack & kStreamTilerOom);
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
        /* Not the opposite of the last request: while the firmware has not seen that one yet, two of them would cancel
         * each other out, and the job would wait for its memory for ever. */
        view.in->doorbell_req = (view.in->doorbell_req & ~answered) | (~view.out->doorbell_ack & answered);
        ring_slot(group.slot - 1u);
    }
}

Vm *vm_for(uintptr_t owner, uint32_t handle) noexcept {
    return handle != 0u && handle < kVms && g->vm[handle].owner == owner ? &g->vm[handle] : nullptr;
}
template <typename T, uint32_t N> T *entry_for(T (&table)[N], uintptr_t owner, uint32_t handle) noexcept {
    return handle != 0u && handle <= N && table[handle - 1u].owner == owner ? &table[handle - 1u] : nullptr;
}

/* The addresses are about to be unmapped or mapped anew. False when that would cut an imported buffer: its pages are not
 * in the pool's list, so how much of them is mapped is only known for all or nothing. */
bool forget_imports(uint32_t vm, uint64_t va, uint64_t size) noexcept {
    constexpr bool kCheckThenDo[] = {true, false};
    for (bool check : kCheckThenDo)
        for (uint32_t i = 0u; i < g->imports; ++i) {
            const Import &import = g->import[i];
            if (import.bo == 0u || import.vm != vm) continue;
            Bo &bo = g->bo[import.bo - 1u];
            if (bo.mapped == 0u || import.va >= va + size || import.va + bo.size <= va) continue;
            if (check && (import.va < va || import.va + bo.size > va + size)) return false;
            if (!check) bo.mapped = 0u;
        }
    return true;
}

bool map_import(uint32_t vm, uint64_t va, Bo &bo, uint64_t leaf) noexcept {
    Import &import = g->import[bo.import - 1u];
    import.vm = vm;
    import.va = va;
    bo.mapped = bo.size;
    uint64_t offset = 0u, pa = 0u, size = 0u;
    while (offset < bo.size) {
        if (!surface_piece(import.surface, offset, pa, size) || !map_range(vm, va + offset, size, pa, leaf))
            return false;
        offset += size;
    }
    return true;
}

void bo_close(Bo &bo) noexcept {
    if (bo.mapped == 0u && !client_maps(bo)) {
        bo_free(bo);
    } else {
        if (!bo.closed) ++g->closed;
        bo.closed = true;
        bo.owner = kKernelOwner;
    }
}

/* Its groups are gone. */
void vm_free(uint32_t index) noexcept {
    Vm &vm = g->vm[index];
    for (Heap &heap : g->heap)
        if (heap.owner != 0u && heap.vm == index) heap_free(heap);
    (void)forget_imports(index, 0u, 1ULL << 48);
    (void)map_range(index, 0u, 1ULL << 48, 0u, 0u);
    /* Without its address space switched off the GPU might still walk the tables. */
    if (flush_and_sweep(index) && vm_off(index)) {
        give(vm.heap_contexts);
        free_tables(vm.root);
        vm = {};
    } else {
        report("an address space did not stop");
        vm.owner = kKernelOwner;
    }
}

/* A buffer in memory that is not the pool's */
IOReturn import_memory(uintptr_t owner, Surface &surface, mali_bo &out) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    uint32_t import = 0u;
    while (import < kImports && g->import[import].bo != 0u)
        ++import;
    const uint32_t i = import < kImports ? bo_free_entry() : kBos;
    if (i == kBos) {
        surface_close(surface);
        return kIOReturnNoMemory;
    }
    if (import >= g->imports) g->imports = import + 1u;
    g->import[import] = {surface, i + 1u, 0u, 0u};
    g->bo[i] = {owner, 0u, surface.size, 0u, surface.memory, false, import + 1u};
    out = {i + 1u, 0u, surface.size};
    return kIOReturnSuccess;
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
    info.memory = pool_size(g_bo_pool) + g->borrow_most;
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
    uint32_t index = 1u;
    while (index < kVms && g->vm[index].owner != 0u)
        ++index;
    if (index == kVms) return kIOReturnNoMemory;
    Vm &vm = g->vm[index];
    if (!take(vm.root, kPage)) return kIOReturnNoMemory;
    if (!take(vm.heap_contexts, kPage)) {
        give(vm.root);
        return kIOReturnNoMemory;
    }
    vm.owner = owner;
    vm.pid = kpi_proc_selfpid();
    vm.user_range = args.user_va_range;
    vm.heap_contexts_va = round_up(vm.user_range, kBlock);
    vm.next_va = vm.heap_contexts_va + kBlock;
    if (!map_range(index, vm.heap_contexts_va, kPage, vm.heap_contexts.pa, kLeafGpuCached)) {
        vm_free(index);
        return kIOReturnNoMemory;
    }
    args.handle = index;
    return kIOReturnSuccess;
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
    const uint64_t size = round_up(args.size, kUserPage);
    if (args.size == 0u || size < args.size) return kIOReturnBadArgument;
    {
        const platform::ScopedIoLock lock(g_lock);
        args.handle = may_have(owner, size) ? bo_alloc(owner, size, 0u) : 0u;
        if (args.handle == 0u) {
            sweep();
            args.handle = may_have(owner, size) ? bo_alloc(owner, size, 0u) : 0u;
        }
        args.size = size;
        if (args.handle != 0u) return kIOReturnSuccess;
        if (size > g->borrow_most || g->borrowed > g->borrow_most - size) {
            report_memory(size);
            return kIOReturnNoMemory;
        }
        g->borrowed += size;
    }
    /* without the lock: macOS may have to page something out first */
    Surface surface{};
    const IOReturn result = memory_borrow(size, (args.flags & MALI_BO_CACHED) != 0u, surface)
                                ? import_memory(owner, surface, args)
                                : kIOReturnNoMemory;
    if (result != kIOReturnSuccess) {
        const platform::ScopedIoLock lock(g_lock);
        g->borrowed -= size;
        report_memory(size);
    }
    return result;
}

IOReturn bo_import(uintptr_t owner, const mali_bo_import &args, mali_bo &out) noexcept {
    Surface surface{};
    if (!surface_open(args.surface, args.pid, surface)) return kIOReturnNotFound;
    return import_memory(owner, surface, out);
}

IOReturn bo_import_user(uintptr_t owner, const mali_bo_user &args, mali_bo &out) noexcept {
    Surface surface{};
    if (!memory_open(args.address, args.size, args.read_only != 0u, surface)) return kIOReturnBadArgument;
    return import_memory(owner, surface, out);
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
    Bo *import = nullptr;
    if (args.bo != 0u) {
        Bo *bo = entry_for(g->bo, owner, args.bo);
        if (!bo) return kIOReturnNotFound;
        if (args.bo_offset > bo->size || args.size > bo->size - args.bo_offset) return kIOReturnBadArgument;
        if (bo->import != 0u) {
            if (bo->mapped != 0u || args.size != bo->size) return kIOReturnBadArgument;
            import = bo;
        }
        pa = bo->pa + args.bo_offset;
        leaf = (args.flags & MALI_BIND_UNCACHED) != 0u ? kLeafData : kLeafGpuCached;
        if ((args.flags & MALI_BIND_READONLY) != 0u) leaf |= kPteReadOnly;
        if ((args.flags & MALI_BIND_NOEXEC) == 0u) leaf &= ~kPteNoExec;
    }
    if (!forget_imports(args.vm, args.va, args.size)) return kIOReturnBadArgument;
    const bool mapped = import ? map_import(args.vm, args.va, *import, leaf)
                               : map_range(args.vm, args.va, args.size, pa, leaf);
    if (!mapped) {
        (void)map_range(args.vm, args.va, args.size, 0u, 0u);
        if (import) import->mapped = 0u;
    }
    if (!flush_and_sweep(args.vm)) return kIOReturnIOError;
    return mapped ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn group_create(uintptr_t owner, const mali_group_create &args, bool privileged,
                      uint32_t &handle) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    Vm *vm = vm_for(owner, args.vm);
    if (!vm) return kIOReturnNotFound;
    if (args.queue_count == 0u || args.queue_count > MALI_MAX_QUEUES) return kIOReturnBadArgument;
    for (uint32_t q = 0u; q < args.queue_count; ++q)
        if (args.ring_size[q] < kPage || args.ring_size[q] > kMaxRing ||
            (args.ring_size[q] & (args.ring_size[q] - 1u)) != 0u)
            return kIOReturnBadArgument;
    uint32_t index = 0u;
    while (index < kGroups && (g->group[index].owner != 0u || g->place[index].stuck))
        ++index;
    SlotView view{};
    if (index == kGroups || !slot_view(0u, view) || !place_prepare(index, view)) return kIOReturnNoMemory;
    Group &group = g->group[index];
    group.owner = owner;
    group.vm = args.vm;
    group.queues = args.queue_count;
    group.privileged = privileged;
    group.args = args;
    group.sync_va = vm->next_va;
    vm->next_va += kUserPage + MALI_MAX_QUEUES * (uint64_t{kUserPage} + kMaxRing);
    /* The counters stay the entry's for ever, because programs may still map them after the group is gone. */
    Block &sync = g->place[index].sync;
    bool ok = sync.va || take(sync, kUserPage, kUserPage);
    if (ok) mem_zero(sync.va, sync.size);
    group.sync = sync;
    ok = ok && map_range(args.vm, group.sync_va, kUserPage, group.sync.pa, kLeafData);
    for (uint32_t q = 0u; ok && q < group.queues; ++q)
        ok = take(group.queue[q].ring, args.ring_size[q]) &&
             map_range(args.vm, group.sync_va + kUserPage * (q + 1u) + q * kMaxRing, args.ring_size[q],
                       group.queue[q].ring.pa, kLeafData);
    if (!ok || !vm_flush(args.vm)) {
        group_free(index);
        return kIOReturnNoMemory;
    }
    handle = index + 1u; /* it starts with its first job */
    static uint32_t most;
    if (handle > most) {
        most = handle;
        uint64_t used = 0u;
        for (const Bo &bo : g->bo)
            if (bo.owner != 0u && bo.import == 0u) used += bo.size;
        klog("[MALUM-MALI] %u of %u groups, %llu of %llu MiB for buffers; %u + %u KiB to put a group aside\n",
             handle, kGroups, used >> 20, pool_size(g_bo_pool) >> 20, view.control->suspend_size >> 10,
             view.control->protected_suspend_size >> 10);
    }
    return kIOReturnSuccess;
}

IOReturn group_destroy(uintptr_t owner, uint32_t handle) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    if (!entry_for(g->group, owner, handle)) return kIOReturnNotFound;
    group_free(handle - 1u);
    return kIOReturnSuccess;
}

/* What a group that has not finished a job for a second is waiting for */
void report_stuck(uint32_t index) noexcept {
    Group &group = g->group[index];
    const uint64_t now = now_usec();
    const auto *done = reinterpret_cast<const volatile uint64_t *>(group.sync.va);
    if (done[0] != group.seen || group.seen_at == 0u || group_idle(group)) {
        group.seen = done[0];
        group.seen_at = now;
        return;
    }
    if (now - group.seen_at < 1000000u || group.fatal != 0u) return;
    group.seen_at = now;
    klog("[MALUM-MALI] group %u stands still at job %llu of %llu, slot %u, address space %u, parked %u\n",
         index + 1u, done[0], group.queue[0].seqno, group.slot, g->vm[group.vm].as, group.parked);
    for (uint32_t i = group.answers > 4u ? group.answers - 4u : 0u; i < group.answers; ++i) {
        const HeapAnswer &a = group.answer[i % 4u];
        klog("[MALUM-MALI]  heap answer %u, %llu ms ago: pictures %u %u %u, %u chunks\n", i,
             (now - a.at) / 1000u, a.started, a.tiled, a.rendered, a.chunks);
    }
    for (uint32_t slot = 0u; slot < kSlots; ++slot) {
        SlotView view{};
        StreamView stream{};
        if (g->slot[slot] == 0u || !slot_view(slot, view) || !stream_view(view, 0u, stream)) continue;
        const uint32_t wanted =
            ~view.out->ack & kReqStatus; /* the status is only as new as the last request for it */
        view.in->req = (view.in->req & ~kReqStatus) | wanted;
        ring_slot(slot);
        const bool fresh = wait_ms(10u, [&] { return (view.out->ack & kReqStatus) == wanted; });
        klog("[MALUM-MALI]  slot %u group %u%s%s: req 0x%x ack 0x%x, stream req 0x%x ack 0x%x, at 0x%llx, "
             "wait 0x%x, blocked "
             "%u, resources 0x%x, scoreboards 0x%x, pictures %u %u %u\n",
             slot, g->slot[slot], group_idle(g->group[g->slot[slot] - 1u]) ? " idle" : "",
             fresh ? "" : " old", view.in->req, view.out->ack, stream.in->req, stream.out->ack,
             stream.out->command_pointer, stream.out->wait, stream.out->blocked_reason, stream.out->resource,
             stream.out->scoreboards, stream.out->heap_vt_start, stream.out->heap_vt_end,
             stream.out->heap_frag_end);
    }
}

/* attend() calls it about every millisecond while there is work, and stands still when there is none. */
void take_turns() noexcept {
    constexpr uint64_t kLongestTick = 3000u;
    static uint64_t last;
    const uint64_t now = now_usec(), tick = now - last < kLongestTick ? now - last : kLongestTick;
    last = now;
    uint32_t busy = 0u, asked = 0u;
    SlotView view{};
    for (uint32_t slot = 1u; slot < kSlots; ++slot)
        if (g->slot[slot] != 0u && !group_idle(g->group[g->slot[slot] - 1u])) busy |= 1u << slot;
    const uint32_t changed = g_turns.next(busy, static_cast<uint32_t>(tick)) & ~g->stuck_slots;
    for (uint32_t slot = 1u; slot < kSlots; ++slot) {
        if ((changed >> slot & 1u) == 0u || g->slot[slot] == 0u || !slot_view(slot, view)) continue;
        view.in->endpoint_req = (view.in->endpoint_req & 0x0fffffffu) | uint32_t{g_turns.priority[slot]}
                                                                            << 28;
        dsb_sy();
        view.in->req = (view.in->req & ~kReqEndpoints) | (~view.out->ack & kReqEndpoints);
        asked |= 1u << slot;
    }
    if (asked != 0u) ring_slots(asked);
}

/* What Panthor does on interrupts and in its ticks, once per millisecond while there is work: groups that had to pause go on,
 * and requests are answered. A job that waits for more memory keeps the tiler, so all other programs wait with it. When its
 * own client had to ask for the answer, and got no processor time for that, a picture took longer than the client waits. */
void attend(void *) noexcept {
    (void)make_current_thread_realtime(4000u, 2000u);
    for (;;) {
        kpi_IOLockLock(g_lock);
        bool work = false;
        for (uint32_t i = 0u; i < kGroups; ++i) {
            const Group &group = g->group[i];
            if (group.owner == 0u || group.fatal != 0u || group_idle(group)) continue;
            work = true;
            if (group.slot == 0u) (void)group_on(i, false);
            answer_events(i);
            report_stuck(i);
        }
        if (work) take_turns();
        if (!work) (void)kpi_IOLockSleep(g_lock, &g_work, 0u);
        kpi_IOLockUnlock(g_lock);
        kpi_IOSleep(1u);
    }
}

IOReturn group_state(uintptr_t owner, uint32_t handle, uint32_t &fatal_queues) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    const Group *group = entry_for(g->group, owner, handle);
    if (!group) return kIOReturnNotFound;
    answer_events(handle - 1u); /* attend() would do it a little later */
    fatal_queues = group->fatal;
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
    if (!group_on(index, true)) return group->fatal != 0u ? kIOReturnAborted : kIOReturnBusy;
    if (!slot_view(group->slot - 1u, view) || !stream_view(view, args.queue, stream)) return kIOReturnIOError;
    Queue &queue = group->queue[args.queue];
    volatile uint64_t *input = queue_input(index, args.queue);
    const volatile uint64_t *extract = queue_output(index, args.queue);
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
    g_gpu.wr32(doorbell(group->slot), 1u);
    kpi_IOLockWakeup(g_lock, &g_work, true);
    return kIOReturnSuccess;
}

/* Chunks are chained newest first; each begins with the address of the next one and its size in pages. */
IOReturn heap_create(uintptr_t owner, const mali_heap_create &args, mali_heap &out) noexcept {
    const platform::ScopedIoLock lock(g_lock);
    Vm *vm = vm_for(owner, args.vm);
    if (!vm) return kIOReturnNotFound;
    const uint32_t max_chunks =
        args.max_chunk_count > args.initial_chunk_count ? args.max_chunk_count : args.initial_chunk_count;
    if (args.initial_chunk_count == 0u || max_chunks > kHeapChunks || args.chunk_size < 0x20000u ||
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
    heap.max_chunks = max_chunks;
    heap.chunk_size = args.chunk_size;
    heap.chunk_stride = round_up(args.chunk_size, kBlock);
    heap.first_va = round_up(vm->next_va, kBlock);
    vm->next_va = heap.first_va + max_chunks * heap.chunk_stride + kBlock;
    vm->heaps |= 1ULL << slot;
    uint64_t newest = 0u;
    for (uint32_t i = 0u; i < args.initial_chunk_count; ++i) {
        if (!heap_extend(heap, newest != 0u ? newest | args.chunk_size >> 12 : 0u)) {
            heap_free(heap);
            return kIOReturnNoMemory;
        }
        newest = heap.first_va + i * heap.chunk_stride;
    }
    mem_zero(vm->heap_contexts.va + slot * kHeapContextSize, kHeapContextSize);
    if (!vm_flush(args.vm)) {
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

bool start(uint64_t firmware, const Memory &memory, uint32_t mhz) noexcept {
    if (firmware % kBlock != 0u || firmware + kMemorySize > 0xe0000000ULL || memory.base % kBlock != 0u ||
        memory.size < kBlock || memory.size > 1ULL << 36 || memory.base >= 1ULL << 40 ||
        !g_kernel.map(firmware, kMemorySize)) {
        klog("[MALUM-MALI] malum_mali_mem=0x%llx, malum_mali_pool=0x%llx + 0x%llx: not usable\n", firmware,
             memory.base, memory.size);
        return false;
    }
    /* The bootloader wrote here through its caches. */
    cpu_cache_clean_inv(const_cast<uint8_t *>(g_kernel.raw()), kMemorySize);
    g_lock = kpi_IOLockAlloc();
    g = static_cast<State *>(kpi_IOMallocData(sizeof(State)));
    /* neither list is full before its memory or the table of buffers is */
    if (!g_lock || !g ||
        !pool_init(g_kernel_pool, firmware + kFirmwareMax, firmware + kMemorySize,
                   static_cast<uint32_t>((kMemorySize - kFirmwareMax) / kPage)) ||
        !pool_init(g_bo_pool, memory.base, memory.base + memory.size, kBos + 1u) ||
        (memory.gap_size != 0u && !pool_reserve(g_bo_pool, memory.gap, memory.gap_size, kBos)))
        return false;
    kpi_bzero(g, sizeof(State));
    g->borrow_most = memory.borrow;
    klog("[MALUM-MALI] %llu MiB for buffers, and as much as %llu MiB of macOS's\n",
         pool_size(g_bo_pool) >> 20, memory.borrow >> 20);
    if (!power_on(mhz)) {
        klog("[MALUM-MALI] the GPU did not come on\n");
        return false;
    }
    if (!load_firmware(const_cast<const uint8_t *>(g_kernel.raw())) || !as_enable(0u, 0u) || !start_mcu()) {
        report("the firmware did not start");
        return false;
    }
    return kpi_IOCreateThread(attend, nullptr) != nullptr;
}

} // namespace malum::mali
