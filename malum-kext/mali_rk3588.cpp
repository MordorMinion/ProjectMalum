/* Mali-G610 (Valhall, command stream front end) of the RK3588 for macOS 27.2.1 (vma2).
 *
 * Turns the GPU on, loads Arm's firmware into the GPU's microcontroller (MCU), and runs one command stream and one
 * shader as a self-test. Everything is polled. There is no user client yet.
 *
 * Sequences, tables and the test programs are ported from Mali.cpp of https://github.com/Ken-u/Mali at 7167b67
 * (BSD-2-Clause-Patent, see THIRD_PARTY_NOTICES.md), which follows Linux' Panthor driver. The firmware is Arm's
 * arch10.8/mali_csffw.bin from linux-firmware; the bootloader loads it, it is not part of this kernel. */

#include "mali_rk3588.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::mali {

namespace {

using platform::dsb_sy;
using platform::wait_us_until;

constexpr uint64_t kPmuPhys = 0xfd8d8000u;
constexpr uint64_t kCruPhys = 0xfd7c0000u;
constexpr uint64_t kGpuPhys = 0xfb000000u;
constexpr size_t kGpuSize = 0x200000u;
constexpr size_t kMemorySize = 16u << 20;
constexpr size_t kFirmwareMax = 1u << 20;
constexpr size_t kPage = 0x1000u;

/* PMU, power domain 12. Upper half-word: write enables. */
constexpr uint32_t kPmuIdleReq = 0x10cu, kPmuIdleAck = 0x118u, kPmuIdle = 0x120u, kPmuPower = 0x14cu;
constexpr uint32_t kPmuStatus = 0x290u, kPmuGpuOn = 1u << 1;
/* CRU: GPLL (1188 MHz) / 6, and the gates of clk_gpu_src, clk_gpu, clk_gpu_coregroup, clk_gpu_stacks */
constexpr uint32_t kCruSel158 = 0x578u, kCruGate66 = 0x908u;
constexpr uint32_t kGpll198MHz = 0xffu << 16 | 5u, kGpuUngate = 0xd2u << 16;

constexpr uint32_t kGpuId = 0x0u, kMmuFeatures = 0x14u, kIrqRaw = 0x20u, kIrqClear = 0x24u, kIrqMask = 0x28u;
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
constexpr uint64_t kPteValid = 3u, kPteUser = 1u << 6, kPteReadOnly = 1u << 7, kPteAccessed = 1u << 10,
                   kPteNotGlobal = 1u << 11;
constexpr uint64_t kPteOuter = 2u << 8, kPteInner = 3u << 8, kPteCached = 1u << 2, kPteNoExec = 1ULL << 54;
constexpr uint64_t kPteAddress = 0x0000fffffffff000ULL;
constexpr uint64_t kLeaf = kPteAccessed | kPteNotGlobal | kPteUser;
constexpr uint64_t kLeafData = kLeaf | kPteOuter | kPteNoExec, kLeafCode = kLeaf | kPteOuter;
constexpr uint64_t kMemAttr = 0x4c4c4c4c9c4c9f4cULL;

constexpr uint32_t kFwMagic = 0xc3f13a6eu, kFwHeader = 20u;
constexpr uint32_t kFwWrite = 1u << 1, kFwExec = 1u << 2, kFwCacheMask = 3u << 3, kFwCached = 1u << 3,
                   kFwProtected = 1u << 5;
constexpr uint32_t kSharedVa = 0x04000000u, kSharedEnd = 0x08000000u;

/* Firmware interface blocks (Linux panthor_fw.h) */
struct GlobalControl {
    uint32_t version, features, input, output, groups, group_stride, perfcnt_size, instr_features;
};
struct GlobalInput {
    uint32_t req, ack_irq_mask, doorbell_req, reserved, progress_timer, poweroff_timer;
    uint64_t core_mask;
};
struct GlobalOutput {
    uint32_t ack, reserved, doorbell_ack;
};
struct GroupControl {
    uint32_t features, input, output, suspend_size, protected_suspend_size, streams, stream_stride;
};
struct GroupInput {
    uint32_t req, ack_irq_mask, doorbell_req, cs_irq_ack, reserved1[4];
    uint64_t allow_compute, allow_fragment;
    uint32_t allow_other, endpoint_req, reserved2[2];
    uint64_t suspend, protected_suspend;
    uint32_t config, trace_config;
};
struct GroupOutput {
    uint32_t ack, reserved, doorbell_ack, cs_irq_req;
};
struct StreamControl {
    uint32_t features, input, output;
};
struct StreamInput {
    uint32_t req, config, reserved1, ack_irq_mask;
    uint64_t ring;
    uint32_t ring_size, reserved2;
    uint64_t heap_start, heap_end, ring_input, ring_output;
};
struct StreamOutput {
    uint32_t ack, reserved1[15];
    uint64_t command_pointer;
    uint32_t wait, resource;
    uint64_t wait_pointer;
    uint32_t wait_value, scoreboards, blocked_reason, wait_value_high, reserved2[6], fault, fatal;
    uint64_t fault_info, fatal_info;
};
static_assert(__builtin_offsetof(GlobalInput, core_mask) == 0x18u &&
              __builtin_offsetof(GroupInput, suspend) == 0x40u);
static_assert(__builtin_offsetof(StreamInput, ring_output) == 0x38u &&
              __builtin_offsetof(StreamOutput, fault) == 0x80u);

constexpr uint32_t kReqProgress = 1u << 1, kReqAlloc = 1u << 2, kReqPoweroff = 1u << 3, kReqPing = 1u << 8;
constexpr uint32_t kStateMask = 7u, kStateStart = 1u, kReqEndpoints = 1u << 4;
constexpr uint32_t kStreamExtractEvent = 1u << 4, kStreamIdleSync = 1u << 8, kStreamIdleEmpty = 1u << 10;

struct Block {
    uint8_t *va;
    uint64_t pa;
    size_t size;
};
struct Queue {
    Block ring, pointers;
    volatile StreamOutput *out;
    uint64_t insert;
};

MmioRegion g_gpu{};
MmioRegion g_memory{};
uint64_t g_memory_pa = 0u;
size_t g_memory_used = 0u;
Block g_mcu_table{}, g_shared{};
volatile GlobalInput *g_in = nullptr;
volatile GlobalOutput *g_out = nullptr;

template <typename Pred> bool wait_ms(uint32_t ms, Pred &&pred) noexcept {
    return wait_us_until(ms * 1000ULL, 10u, pred);
}

void write64(uint32_t off, uint64_t value) noexcept {
    g_gpu.wr32(off, static_cast<uint32_t>(value));
    g_gpu.wr32(off + 4u, static_cast<uint32_t>(value >> 32));
}

/* Never given back: the blocks live as long as the kernel. */
bool take(Block &block, size_t size) noexcept {
    size = (size + kPage - 1u) & ~(kPage - 1u);
    if (size == 0u || size > kMemorySize - g_memory_used) return false;
    block = {const_cast<uint8_t *>(g_memory.raw()) + g_memory_used, g_memory_pa + g_memory_used, size};
    g_memory_used += size;
    mem_zero(block.va, size);
    return true;
}

bool map_pages(const Block &table, uint64_t va, const Block &block, uint64_t leaf) noexcept {
    for (size_t off = 0u; off < block.size; off += kPage) {
        auto *entries = reinterpret_cast<volatile uint64_t *>(table.va);
        for (uint32_t shift = 39u; shift > 12u; shift -= 9u) {
            volatile uint64_t &entry = entries[(va + off) >> shift & 0x1ffu];
            if (entry == 0u) {
                Block next{};
                if (!take(next, kPage)) return false;
                entry = next.pa | kPteValid;
            }
            entries =
                reinterpret_cast<volatile uint64_t *>(g_memory.raw() + ((entry & kPteAddress) - g_memory_pa));
        }
        entries[(va + off) >> 12 & 0x1ffu] = (block.pa + off) | kPteValid | leaf;
    }
    dsb_sy();
    return true;
}

bool as_command(uint32_t as, uint32_t command) noexcept {
    g_gpu.wr32(as_reg(as, kAsCommand), command);
    return wait_ms(100u, [as] { return (g_gpu.rd32(as_reg(as, kAsStatus)) & 1u) == 0u; });
}

/* Lock all addresses, then flush, which also unlocks: makes new page table entries visible. */
bool as_flush(uint32_t as) noexcept {
    write64(as_reg(as, kAsLock), 63u);
    return as_command(as, kAsLockCmd) && as_command(as, kAsFlush);
}

bool as_enable(uint32_t as, const Block &table) noexcept {
    const uint64_t va_bits = g_gpu.rd32(kMmuFeatures) & 0xffu;
    if (!as_flush(as)) return false;
    write64(as_reg(as, kAsTable), table.pa);
    write64(as_reg(as, kAsMemAttr), kMemAttr);
    write64(as_reg(as, kAsConfig), 2ULL << 24 | 1ULL << 30 | 6u | (55u - va_bits) << 6);
    return as_command(as, kAsUpdate);
}

void report(const char *what) noexcept {
    klog("[MALUM-MALI] %s: MCU %u, irq gpu 0x%x job 0x%x mmu 0x%x, GPU fault 0x%x at 0x%x%08x\n", what,
         g_gpu.rd32(kMcuStatus), g_gpu.rd32(kIrqRaw), g_gpu.rd32(kJobIrqRaw), g_gpu.rd32(kMmuIrqRaw),
         g_gpu.rd32(kFaultStatus), g_gpu.rd32(kFaultAddress + 4u), g_gpu.rd32(kFaultAddress));
    for (uint32_t as = 0u; as < 2u; ++as)
        klog("[MALUM-MALI] address space %u: fault 0x%x at 0x%x%08x\n", as, g_gpu.rd32(as_reg(as, kAsFault)),
             g_gpu.rd32(as_reg(as, kAsFaultAddress) + 4u), g_gpu.rd32(as_reg(as, kAsFaultAddress)));
}

bool power_on() noexcept {
    MmioRegion pmu{}, cru{};
    if (!pmu.map(kPmuPhys, 0x400u) || !cru.map(kCruPhys, 0x1000u) || !g_gpu.map(kGpuPhys, kGpuSize))
        return false;
    cru.wr32(kCruSel158, kGpll198MHz);
    cru.wr32(kCruGate66, kGpuUngate);
    if ((pmu.rd32(kPmuStatus) & kPmuGpuOn) == 0u) {
        pmu.wr32(kPmuPower, 1u << 16);
        if (!wait_ms(10u, [&] { return (pmu.rd32(kPmuStatus) & kPmuGpuOn) != 0u; })) return false;
    }
    pmu.wr32(kPmuIdleReq, 1u << 16);
    /* Reading a GPU register while the bus is still idle would hang the CPU. */
    if (!wait_ms(10u, [&] { return ((pmu.rd32(kPmuIdleAck) | pmu.rd32(kPmuIdle)) & 1u) == 0u; }))
        return false;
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
    klog("[MALUM-MALI] Mali-G610 (0x%x) is on, shader cores 0x%x\n", id, g_gpu.rd32(kShaderPresent));
    return true;
}

bool load_firmware(const uint8_t *image) noexcept {
    const auto word = [image](uint32_t off) {
        return *reinterpret_cast<const volatile uint32_t *>(image + off);
    };
    const uint32_t end = word(16u);
    if (word(0u) != kFwMagic || image[5] != 0u || end > kFirmwareMax || !take(g_mcu_table, kPage)) {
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
                if (!map_pages(g_mcu_table, va, block, leaf)) return false;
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

/* One group with one queue in the first slot, running in address space 1. */
constexpr uint64_t kRingVa = 0x20000000u, kDataVa = 0x20010000u, kCodeVa = 0x20020000u, kDescVa = 0x20030000u;
constexpr uint32_t kPointersVa = 0x04100000u, kSuspendVa = 0x04200000u, kProtectedVa = 0x05000000u;

bool start_group(Queue &queue) noexcept {
    const auto *global = shared<GlobalControl>(kSharedVa);
    const auto *group = shared<GroupControl>(kSharedVa + 0x1000u);
    const auto *stream = shared<StreamControl>(kSharedVa + 0x1040u);
    if (!global || !group || !stream || group->streams == 0u) return false;
    auto *in = shared<GroupInput>(group->input);
    const auto *out = shared<GroupOutput>(group->output);
    auto *cs = shared<StreamInput>(stream->input);
    queue.out = shared<StreamOutput>(stream->output);
    if (!in || !out || !cs || !queue.out) return false;
    const uint32_t suspend_size = group->suspend_size, protected_size = group->protected_suspend_size;
    Block suspend{}, protect{};
    if (suspend_size > kProtectedVa - kSuspendVa || protected_size > kSharedEnd - kProtectedVa ||
        !take(queue.pointers, 2u * kPage) || !take(suspend, suspend_size) ||
        (protected_size != 0u && !take(protect, protected_size)) ||
        !map_pages(g_mcu_table, kPointersVa, queue.pointers, kLeafData) ||
        !map_pages(g_mcu_table, kSuspendVa, suspend, kLeafData) ||
        (protected_size != 0u && !map_pages(g_mcu_table, kProtectedVa, protect, kLeafData)) || !as_flush(0u))
        return false;
    cs->ring = kRingVa;
    cs->ring_size = kPage;
    cs->ring_input = kPointersVa;
    cs->ring_output = kPointersVa + kPage;
    cs->config = 1u << 8; /* doorbell 1 */
    cs->ack_irq_mask = ~0u;
    cs->req = kStreamIdleSync | kStreamIdleEmpty | kStreamExtractEvent | kStateStart;
    in->allow_compute = g_gpu.rd32(kShaderPresent);
    in->allow_fragment = 0u;
    in->allow_other = g_gpu.rd32(kTilerPresent);
    in->endpoint_req = 4u | 1u << 16 | 15u << 28; /* 4 compute cores, the tiler, highest priority */
    in->config = 1u;                              /* address space */
    in->suspend = kSuspendVa;
    in->protected_suspend = protected_size != 0u ? kProtectedVa : 0u;
    in->ack_irq_mask = ~0u;
    in->doorbell_req = ~out->doorbell_ack & 1u;
    dsb_sy();
    const uint32_t endpoints = ~out->ack & kReqEndpoints;
    in->req = (in->req & ~(kStateMask | kReqEndpoints)) | kStateStart | endpoints;
    g_in->doorbell_req = (g_in->doorbell_req & ~1u) | (~g_out->doorbell_ack & 1u);
    dsb_sy();
    g_gpu.wr32(doorbell(0u), 1u);
    const uint32_t wanted = kStateStart | endpoints;
    return wait_ms(1000u, [=] { return (out->ack & (kStateMask | kReqEndpoints)) == wanted; }) &&
           wait_ms(300u, [&] { return (queue.out->ack & kStateMask) == kStateStart; });
}

/* `count` is a multiple of 8 instructions, and the ring is never filled twice by the self-test. */
template <size_t N> bool run(Queue &queue, const uint64_t (&program)[N]) noexcept {
    static_assert(N % 8u == 0u);
    if (queue.insert + sizeof(program) > queue.ring.size) return false;
    auto *ring = reinterpret_cast<volatile uint64_t *>(queue.ring.va + queue.insert);
    for (size_t i = 0u; i < N; ++i)
        ring[i] = program[i];
    queue.insert += sizeof(program);
    auto *input = reinterpret_cast<volatile uint64_t *>(queue.pointers.va);
    const auto *extract = reinterpret_cast<const volatile uint64_t *>(queue.pointers.va + kPage);
    input[1] = *extract;
    dsb_sy();
    input[0] = queue.insert;
    dsb_sy();
    g_gpu.wr32(doorbell(1u), 1u);
    return wait_ms(1000u, [&] { return *extract >= queue.insert; });
}

/* Command stream instructions (Mesa's genxml/v10.xml) */
constexpr uint64_t op(uint32_t code, uint32_t reg, uint64_t value) noexcept {
    return static_cast<uint64_t>(code) << 56 | static_cast<uint64_t>(reg) << 48 | value;
}
constexpr uint64_t move48(uint32_t reg, uint64_t value) noexcept {
    return op(1u, reg, value);
}
constexpr uint64_t move32(uint32_t reg, uint32_t value) noexcept {
    return op(2u, reg, value);
}
constexpr uint64_t wait_slot(uint32_t slot) noexcept {
    return op(3u, 0u, 1ULL << slot << 16);
}
constexpr uint64_t store(uint32_t reg, uint32_t address, uint32_t mask) noexcept {
    return op(21u, reg, static_cast<uint64_t>(address) << 40 | mask << 16);
}
constexpr uint64_t kUseSlots = op(23u, 0u, 3u); /* endpoint work signals slot 3, everything else slot 0 */
constexpr uint64_t kWantCompute = op(34u, 0u, 1u);
constexpr uint64_t kRunCompute = op(4u, 0u, 1u | 2u << 14);
constexpr uint64_t kFlushCaches = op(36u, 0u, 3u | 3u << 4 | 2u << 8 | 44ULL << 40);

/* Valhall: IADD_IMM.i32 rN, 0, #value; and STORE.i32.slot0.end @r0, ^r2, offset:0 */
constexpr uint64_t shader_set(uint32_t reg, uint32_t value) noexcept {
    return 0xc0u | static_cast<uint64_t>(value) << 8 | static_cast<uint64_t>(0xc0u + reg) << 40 |
           0x0110ULL << 48;
}
constexpr uint64_t kShaderStoreEnd = 0x7861400218000042ULL;

bool self_test() noexcept {
    Queue queue{};
    Block table{}, data{}, code{}, desc{};
    if (!take(table, kPage) || !take(queue.ring, kPage) || !take(data, kPage) || !take(code, kPage) ||
        !take(desc, kPage) || !map_pages(table, kRingVa, queue.ring, kLeafData) ||
        !map_pages(table, kDataVa, data, kLeafData) || !map_pages(table, kCodeVa, code, kLeafCode) ||
        !map_pages(table, kDescVa, desc, kLeafData) || !as_enable(1u, table) || !start_group(queue)) {
        report("the first group did not start");
        return false;
    }
    const auto *result = reinterpret_cast<const volatile uint32_t *>(data.va);
    constexpr uint32_t kStreamValue = 0x600dcafeu, kShaderValue = 0xc0ffee42u, kDone = 0xd0de0001u;

    const uint64_t first[] = {
        kUseSlots, move48(0u, kDataVa), move32(2u, kStreamValue), store(2u, 0u, 1u), wait_slot(0u), 0u, 0u,
        0u};
    const bool stream_ok = run(queue, first) && result[0] == kStreamValue;
    klog("[MALUM-MALI] command stream: read 0x%x, wanted 0x%x\n", result[0], kStreamValue);

    auto *shader = reinterpret_cast<volatile uint64_t *>(code.va);
    shader[0] = shader_set(0u, kShaderValue);
    shader[1] = shader_set(2u, static_cast<uint32_t>(kDataVa + 0x100u));
    shader[2] = shader_set(3u, 0u);
    shader[3] = kShaderStoreEnd;
    auto *words = reinterpret_cast<volatile uint32_t *>(desc.va);
    words[0] = 8u | 1u << 4; /* shader program: compute */
    words[2] = static_cast<uint32_t>(kCodeVa);
    words[17] = 0x1fu; /* local storage: none */
    const uint64_t second[] = {
        kWantCompute,         kUseSlots,
        move48(16u, kDescVa), move48(24u, kDescVa + 0x40u), /* program, local storage */
        move48(0u, 0u),       move48(8u, 0u),               /* no resources */
        move32(32u, 0u),      move32(33u, 0u),
        move32(34u, 0u),      move32(35u, 0u),
        move32(36u, 0u),      move32(37u, 1u),
        move32(38u, 1u),      move32(39u, 1u), /* one workgroup of one thread */
        kRunCompute,          wait_slot(3u),
        move32(44u, 0u),      kFlushCaches,
        wait_slot(0u),        move48(40u, kDataVa + 0x200u),
        move32(42u, kDone),   store(42u, 40u, 1u),
        wait_slot(0u),        0u};
    const bool shader_ok =
        stream_ok && run(queue, second) && result[64] == kShaderValue && result[128] == kDone;
    klog("[MALUM-MALI] shader: read 0x%x and 0x%x, wanted 0x%x and 0x%x\n", result[64], result[128],
         kShaderValue, kDone);
    if (!shader_ok) {
        klog("[MALUM-MALI] stream fault 0x%x, fatal 0x%x, blocked %u\n", queue.out->fault, queue.out->fatal,
             queue.out->blocked_reason);
        report("self-test failed");
    }
    return shader_ok;
}

} // namespace

bool start(uint64_t memory) noexcept {
    if (memory % kFirmwareMax != 0u || memory + kMemorySize > 0x100000000ULL ||
        !g_memory.map(memory, kMemorySize)) {
        klog("[MALUM-MALI] malum_mali_mem=0x%llx is not usable\n", static_cast<unsigned long long>(memory));
        return false;
    }
    /* The bootloader wrote here through its caches. */
    cpu_cache_clean_inv(const_cast<uint8_t *>(g_memory.raw()), kMemorySize);
    g_memory_pa = memory;
    g_memory_used = kFirmwareMax;
    if (!power_on()) {
        klog("[MALUM-MALI] the GPU did not come on\n");
        return false;
    }
    if (!load_firmware(const_cast<const uint8_t *>(g_memory.raw())) || !as_enable(0u, g_mcu_table) ||
        !start_mcu()) {
        report("the firmware did not start");
        return false;
    }
    const bool ok = self_test();
    klog("[MALUM-MALI] self-test %s, %u KiB used\n", ok ? "passed" : "failed",
         static_cast<uint32_t>(g_memory_used >> 10));
    return ok;
}

} // namespace ravyn::mali
