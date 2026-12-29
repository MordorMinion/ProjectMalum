/* The RK3588's video decoder, the first of its two VDPU381 cores: power, clock, IOMMU and one job after the other. What the registers
 * mean is the program's business (Rockchip's MPP, Apache-2.0). It can only reach its own buffers: every address in them goes
 * through the IOMMU.
 *
 * Power, clocks and resets: Linux, pm-domains.c, clk-rk3588.c, rst-rk3588.c (GPL-2.0; docs/rk3588/licensing.md). The core's registers:
 * Rockchip's kernel, mpp_rkvdec2.c (GPL-2.0+ or MIT, used under MIT). */

#include "vdec_rk3588.hpp"
#include "av1_rk3588.hpp"
#include "fair_lock_kernel.hpp"
#include "irq_kernel.hpp"
#include "malum_platform.hpp"
#include "mali_surface.hpp"
#include "rga_rk3588.hpp"
#include "rockchip_iommu.hpp"
#include "vdec_mmu.hpp"
#include "vdec_uapi.h"
#include "vma2_kpi.hpp"

namespace malum::vdec {

namespace {

using mali::Surface;
using platform::dsb_sy;
using platform::wait_us_until;

constexpr uint64_t kPmuPhys = 0xfd8d8000u, kCruPhys = 0xfd7c0000u, kCorePhys = 0xfdc38000u;
/* PMU. The decoder's domain is inside of two others, "vcodec" and "vdpu". The upper half-word enables the write. */
constexpr uint32_t kPmuIdleReq = 0x10cu, kPmuIdleAck = 0x118u, kPmuIdle = 0x120u, kPmuGate = 0x14cu;
constexpr uint32_t kPmuStatus = 0x180u, kPmuRepair = 0x290u;
struct Domain {
    const char *name;
    uint32_t gate, off, on,
        idle; /* bits: `off` of kPmuStatus or `on` of kPmuRepair tells, `idle` of the bus requests */
};
constexpr Domain kDomains[] = {{"vcodec", 1u << 2, 1u << 2, 0u, 0u},
                               {"vdpu", 1u << 10, 0u, 1u << 9, 1u << 8},
                               {"rkvdec0", 1u << 8, 0u, 1u << 7, 1u << 6}};
/* CRU. GPLL runs at 1188 MHz, CPLL at 1500. */
constexpr uint32_t kSel89 = 0x464u, kSel90 = 0x468u, kSel91 = 0x46cu, kSel98 = 0x488u, kGate40 = 0x8a0u,
                   kGate44 = 0x8b0u, kReset40 = 0xaa0u;
constexpr uint32_t kCoreResets = 0x3f8u; /* bits 3 to 9: both buses, their interfaces and the three cores */
constexpr uint32_t kCoreMhz = 594u;
/* The core: registers, its caches, two IOMMUs. */
constexpr uint32_t kRegs = 0x100u, kStatus = kRegs + VDEC_STATUS * 4u;
constexpr uint32_t kCacheClear[] = {0x610u, 0x650u, 0x690u}, kCacheMode[] = {0x61cu, 0x65cu, 0x69cu};
constexpr uint32_t kCacheOn = 0x13u; /* cacheable, allocate on reads, lines of 64 bytes */
constexpr uint32_t kMmu[] = {0x700u, 0x740u};
constexpr uint32_t kRaw = 1u << 1, kReady = 1u << 2, kErrors = 0xf8u;
constexpr uint32_t kLongestJobUs = 500000u;
constexpr uint32_t kControl = 11u, kNoInterrupt = 1u << 4; /* a register of the job: "dec_irq_dis" */

constexpr uint32_t kClients = 32u, kBuffers = 2048u;
constexpr uint32_t kFirstAddress = 0x00100000u, kAddressEnd = 0xf0000000u, kAddressStep = 0x10000u;
constexpr uint64_t kMostBytes = 256ull << 20;

struct Client {
    const void *owner;
    uint32_t directory;
    uint32_t
        av1; /* 1 + the directory for the AV1 decoder, which has the same buffers at the same addresses; 0: not used yet */
};
struct Buffer {
    const void *owner;
    Surface memory;
    uint32_t address;
};
struct State {
    Tables tables;
    Tables
        av1; /* of the AV1 decoder's IOMMU, which finds none above 4 GiB. Without words: malum_av1_tables is not there */
    Client client[kClients];
    Buffer buffer[kBuffers];
    uint32_t directory; /* 1 + the one the IOMMUs have */
    bool powered;
};

MmioRegion g_core{}, g_pmu{}, g_cru{}, g_av1_tables{};
platform::UncachedDmaRegion g_table_memory{};
FairLock
    g_lock{}; /* while the decoder works for a program, and for all that is said of programs and their buffers here */
IOLock *g_nap = nullptr;
/* While the 2D engine works for a program (rga_rk3588.hpp). Who changes the programs and their buffers has this one too, after g_lock:
 * so a picture can be decoded and another one unpacked at the same time, and no memory goes away under either. */
FairLock g_unpack_lock{};
FairLock g_av1_lock{}; /* the same for the AV1 decoder, after g_unpack_lock */
State *g = nullptr;

/* For who changes the programs and their buffers */
class ScopedAll {
    const FairTurn decoder_{g_lock}, unpack_{g_unpack_lock}, av1_{g_av1_lock};
};

DeviceInterrupt g_interrupt{};
IOService *g_line = nullptr; /* there is an interrupt */
bool g_alive = false;        /* the core has power: the handler may touch it */
uint32_t g_ended = 0u;       /* the status of the job that ended, from the handler */
uint32_t g_missed = 0u;

/* While one of these is there, the handler does not run: disableInterrupt() waits for one that does. */
class ScopedMask {
  public:
    ScopedMask() noexcept {
        if (g_line) (void)kpi_IOService_disableInterrupt(g_line, 0);
    }
    ~ScopedMask() noexcept {
        if (g_line) (void)kpi_IOService_enableInterrupt(g_line, 0);
    }
    ScopedMask(const ScopedMask &) = delete;
    ScopedMask &operator=(const ScopedMask &) = delete;
};

/* In interrupt context. The line is high until the status is written, which also takes the status away. */
void on_interrupt(OSObject *, void *, IOService *, int) noexcept {
    if (!__atomic_load_n(&g_alive, __ATOMIC_ACQUIRE)) return;
    const uint32_t status = g_core.rd32(kStatus);
    g_core.wr32(kStatus, 0u);
    dsb_sy();
    if ((status & kRaw) != 0u) __atomic_store_n(&g_ended, status, __ATOMIC_RELEASE);
    g_interrupt.signal();
}

bool domain_on(const Domain &domain) noexcept {
    const auto is_on = [&] {
        return domain.off != 0u ? (g_pmu.rd32(kPmuStatus) & domain.off) == 0u
                                : (g_pmu.rd32(kPmuRepair) & domain.on) != 0u;
    };
    if (!is_on()) g_pmu.wr32(kPmuGate, domain.gate << 16);
    bool ok = wait_us_until(10000u, 10u, is_on);
    if (ok && domain.idle != 0u) {
        g_pmu.wr32(kPmuIdleReq, domain.idle << 16);
        /* Reading a register while the bus is still idle would hang the CPU. */
        ok = wait_us_until(10000u, 10u, [&] {
            return ((g_pmu.rd32(kPmuIdleAck) | g_pmu.rd32(kPmuIdle)) & domain.idle) == 0u;
        });
    }
    if (!ok)
        klog("[MALUM-VDEC] no power for %s: gates 0x%x, off 0x%x, on 0x%x, idle 0x%x\n", domain.name,
             g_pmu.rd32(kPmuGate), g_pmu.rd32(kPmuStatus), g_pmu.rd32(kPmuRepair), g_pmu.rd32(kPmuIdle));
    return ok;
}

bool power_on() noexcept {
    if (g->powered) return true;
    /* the buses' clocks from CPLL / 2 = 750 MHz, the bitstream units and the core from GPLL / 2 = 594 */
    g_cru.wr32(kSel98, 0x0600u << 16 | 0x007fu << 16 | 1u << 5 | 1u);
    g_cru.wr32(kSel89, 0xffffu << 16 | 1u << 14 | 1u << 9 | 1u << 7 | 1u << 2);
    g_cru.wr32(kSel90, 0x1fffu << 16 | 1u << 11 | 1u << 6 | 1u);
    g_cru.wr32(kSel91, 0x003fu << 16 | 1u);
    g_cru.wr32(kGate44, 0x00ffu << 16);
    g_cru.wr32(kGate40, 0x03ffu << 16);
    for (const Domain &domain : kDomains)
        if (!domain_on(domain)) return false;
    g->powered = true;
    g_core.wr32(kStatus, 0u);
    __atomic_store_n(&g_alive, true, __ATOMIC_RELEASE);
    /* Only now: before, a line that is high by chance could not be silenced. */
    if (!g_line && g_interrupt.enable())
        g_line = take_interrupt("/arm-io/malum-vdec", 0, on_interrupt, nullptr);
    klog("[MALUM-VDEC] on, hardware 0x%x, %s\n", g_core.rd32(kRegs),
         g_line ? "with an interrupt" : "without an interrupt");
    return true;
}

/* After a job that went wrong nothing of it may write any more, and the next has to work: the domain goes off, with its buses at rest
 * and all of it in reset, and on again. A reset alone left the core without an answer to any job. */
void reset() noexcept {
    const Domain &core = kDomains[2];
    const ScopedMask mask;
    __atomic_store_n(&g_alive, false, __ATOMIC_RELEASE);
    g_pmu.wr32(kPmuIdleReq, core.idle << 16 | core.idle);
    if (!wait_us_until(10000u, 10u,
                       [&] { return (g_pmu.rd32(kPmuIdleAck) & g_pmu.rd32(kPmuIdle) & core.idle) != 0u; }))
        klog("[MALUM-VDEC] the bus does not come to rest\n");
    g_cru.wr32(kReset40, kCoreResets << 16 | kCoreResets);
    g_pmu.wr32(kPmuGate, core.gate << 16 | core.gate);
    (void)wait_us_until(10000u, 10u, [&] { return (g_pmu.rd32(kPmuRepair) & core.on) == 0u; });
    udelay(10u);
    g_pmu.wr32(kPmuGate, core.gate << 16);
    (void)wait_us_until(10000u, 10u, [&] { return (g_pmu.rd32(kPmuRepair) & core.on) != 0u; });
    g_cru.wr32(kReset40, kCoreResets << 16);
    udelay(10u);
    g->directory = 0u;
    g->powered = domain_on(core);
    if (g->powered) g_core.wr32(kStatus, 0u);
    __atomic_store_n(&g_alive, g->powered, __ATOMIC_RELEASE);
}

bool mmu_use(uint32_t directory) noexcept {
    const bool same = g->directory == directory + 1u;
    const uint32_t entry = entry_for(g->tables.pa + uint64_t{directory} * kPageBytes, kValid);
    for (uint32_t mmu : kMmu) {
        if (same)
            iommu::zap(g_core, mmu);
        else if (!iommu::start(g_core, mmu, entry))
            return false;
    }
    g->directory = directory + 1u;
    return true;
}

Client *client_of(const void *owner) noexcept {
    for (Client &client : g->client)
        if (client.owner == owner) return &client;
    return nullptr;
}
Buffer *buffer_of(const void *owner, uint32_t handle) noexcept {
    return handle != 0u && handle <= kBuffers && g->buffer[handle - 1u].owner == owner
               ? &g->buffer[handle - 1u]
               : nullptr;
}

/* Room for `size` bytes and an empty page behind them, 0 if there is none */
uint32_t address_for(const void *owner, uint64_t size) noexcept {
    uint64_t at = kFirstAddress;
    for (bool moved = true; moved;) {
        moved = false;
        for (const Buffer &buffer : g->buffer) {
            const uint64_t end = uint64_t{buffer.address} + buffer.memory.size + kPageBytes;
            if (buffer.owner != owner || at >= end || at + size + kPageBytes <= buffer.address) continue;
            at = (end + kAddressStep - 1u) & ~uint64_t{kAddressStep - 1u};
            moved = true;
        }
    }
    return at + size + kPageBytes <= kAddressEnd ? static_cast<uint32_t>(at) : 0u;
}

template <class Entries> bool buffer_map(Tables &tables, const Buffer &buffer, uint32_t directory) noexcept {
    uint64_t offset = 0u, pa = 0u, size = 0u;
    for (; offset < buffer.memory.size; offset += size)
        if (!mali::surface_piece(buffer.memory, offset, pa, size) ||
            !mmu_map<Entries>(tables, directory, buffer.address + static_cast<uint32_t>(offset), pa, size))
            return false;
    return true;
}

void buffer_free(Buffer &buffer, const Client &client) noexcept {
    mmu_unmap(g->tables, client.directory, buffer.address, buffer.memory.size);
    if (client.av1 != 0u)
        mmu_unmap<VeriSiliconEntries>(g->av1, client.av1 - 1u, buffer.address, buffer.memory.size);
    dsb_sy();
    mali::surface_close(buffer.memory);
    buffer = {};
}

IOReturn buffer_add(const void *owner, Surface &memory, vdec_buffer &out) noexcept {
    const ScopedAll all;
    const Client *client = client_of(owner);
    uint32_t i = 0u;
    while (i < kBuffers && g->buffer[i].owner)
        ++i;
    const uint32_t address = client && i < kBuffers ? address_for(owner, memory.size) : 0u;
    if (address == 0u) {
        mali::surface_close(memory);
        return kIOReturnNoMemory;
    }
    g->buffer[i] = {owner, memory, address};
    if (!buffer_map<RockchipEntries>(g->tables, g->buffer[i], client->directory) ||
        (client->av1 != 0u && !buffer_map<VeriSiliconEntries>(g->av1, g->buffer[i], client->av1 - 1u))) {
        buffer_free(g->buffer[i], *client);
        return kIOReturnNoMemory;
    }
    dsb_sy();
    out = {i + 1u, 0u, memory.size, address, 0u};
    return kIOReturnSuccess;
}

IOReturn client_open(const void *owner) noexcept {
    const ScopedAll all;
    if (!power_on()) return kIOReturnNotReady;
    (void)rga::start(); /* without it, VDEC_UNPACK is not supported */
    Client *client = client_of(nullptr);
    if (!client) return kIOReturnBusy;
    const uint32_t directory = table_take(g->tables);
    if (directory == kTables) return kIOReturnNoMemory;
    *client = {owner, directory, 0u};
    return kIOReturnSuccess;
}

void client_gone(const void *owner) noexcept {
    const ScopedAll all;
    Client *client = client_of(owner);
    if (!client) return;
    for (Buffer &buffer : g->buffer)
        if (buffer.owner == owner) buffer_free(buffer, *client);
    /* the IOMMUs may still have its directory: the next job sets another */
    if (g->directory == client->directory + 1u) g->directory = 0u;
    mmu_free(g->tables, client->directory);
    if (client->av1 != 0u) mmu_free<VeriSiliconEntries>(g->av1, client->av1 - 1u);
    *client = {};
}

void short_nap() noexcept {
    uint64_t nap = 0u;
    kpi_nanoseconds_to_absolutetime(150000u, &nap);
    const platform::ScopedIoLock lock(g_nap);
    (void)kpi_IOLockSleepDeadline(g_nap, &g_nap, kpi_mach_absolute_time() + nap, 0u);
}

/* A job takes some milliseconds: sleep until the interrupt. Without one, look and sleep a little in turns; the same for good after
 * kMissed jobs that ended without telling. */
bool finished(uint32_t &status) noexcept {
    constexpr uint32_t kLongNapUs = 20000u, kMissed = 3u;
    const uint64_t began = now_usec();
    for (;;) {
        const uint32_t ticket = g_interrupt.ticket();
        if ((status = __atomic_load_n(&g_ended, __ATOMIC_ACQUIRE)) != 0u) return true;
        const bool late = now_usec() - began > kLongestJobUs;
        const bool told = g_line && g_missed < kMissed;
        if (!told) {
            short_nap();
        } else if (!late && g_interrupt.sleep(ticket, kLongNapUs)) {
            g_missed = 0u;
            continue;
        }
        /* Nobody told: look at the decoder, without the handler, which would take the status away. */
        const ScopedMask mask;
        if ((status = __atomic_load_n(&g_ended, __ATOMIC_ACQUIRE)) != 0u) return true;
        status = g_core.rd32(kStatus);
        if ((status & kRaw) != 0u) {
            g_core.wr32(kStatus, 0u);
            if (told && ++g_missed == kMissed) klog("[MALUM-VDEC] no interrupts: looking instead\n");
            return true;
        }
        if (late) return false;
    }
}

IOReturn run(const void *owner, const vdec_job &job, vdec_result &result) noexcept {
    const FairTurn lock(g_lock);
    const Client *client = client_of(owner);
    if (!client) return kIOReturnNotOpen;
    if (!power_on()) return kIOReturnNotReady;
    if (!mmu_use(client->directory)) {
        reset();
        klog("[MALUM-VDEC] the IOMMU does not answer: 0x%x 0x%x\n", g_core.rd32(kMmu[0] + iommu::kStatus),
             g_core.rd32(kMmu[1] + iommu::kStatus));
        return kIOReturnIOError;
    }
    for (uint32_t cache : kCacheMode)
        g_core.wr32(cache, kCacheOn);
    for (uint32_t cache : kCacheClear)
        g_core.wr32(cache, 1u);
    for (uint32_t i = VDEC_FIRST; i < VDEC_REGISTERS; ++i)
        if (i != VDEC_START && (i < VDEC_STATUS || i >= VDEC_STATUS + VDEC_STATUS_COUNT))
            g_core.wr32(kRegs + i * 4u, i == kControl ? job.reg[i] & ~kNoInterrupt : job.reg[i]);
    __atomic_store_n(&g_ended, 0u, __ATOMIC_RELEASE);
    dsb_sy();
    const uint64_t began = now_usec();
    g_core.wr32(kRegs + VDEC_START * 4u, 1u);
    uint32_t status = 0u;
    const bool done = finished(status);
    for (uint32_t i = 0u; i < VDEC_STATUS_COUNT; ++i)
        result.status[i] = g_core.rd32(kStatus + i * 4u);
    result.status[0] = status; /* the handler has taken it */
    result.microseconds = static_cast<uint32_t>(now_usec() - began);
    if (done && (status & kReady) != 0u && (status & kErrors) == 0u) return kIOReturnSuccess;
    static uint32_t told;
    if (told < 40u) {
        ++told;
        klog("[MALUM-VDEC] a job %s: status 0x%x, IOMMUs 0x%x at 0x%x, 0x%x at 0x%x\n",
             done ? "failed" : "did not end", status, g_core.rd32(kMmu[0] + iommu::kRaw),
             g_core.rd32(kMmu[0] + iommu::kFault), g_core.rd32(kMmu[1] + iommu::kRaw),
             g_core.rd32(kMmu[1] + iommu::kFault));
    }
    reset();
    return done ? kIOReturnSuccess : kIOReturnIOError; /* the status tells of errors in the stream */
}

IOReturn unpack(const void *owner, const vdec_unpack &job) noexcept {
    const rga::Picture from{job.from_luma, job.from_chroma, job.from_stride},
        to{job.to_luma, job.to_chroma, job.to_stride};
    if (!rga::possible(from, to, job.width, job.height)) return kIOReturnUnsupported;
    const FairTurn lock(g_unpack_lock);
    const Client *client = client_of(owner);
    if (!client) return kIOReturnNotOpen;
    const uint32_t entry = entry_for(g->tables.pa + uint64_t{client->directory} * kPageBytes, kValid);
    return rga::unpack(entry, from, to, job.width, job.height) ? kIOReturnSuccess : kIOReturnUnsupported;
}

/* Tables in the AV1 decoder's form for all that the program has */
IOReturn av1_open(const void *owner) noexcept {
    const ScopedAll all;
    Client *client = client_of(owner);
    if (!client) return kIOReturnNotOpen;
    if (!g->av1.words || !av1::start(g->av1.words, g->av1.pa)) return kIOReturnUnsupported;
    if (client->av1 != 0u) return kIOReturnSuccess;
    const uint32_t directory = table_take(g->av1);
    if (directory == kTables) return kIOReturnNoMemory;
    for (const Buffer &buffer : g->buffer) {
        if (buffer.owner != owner || buffer_map<VeriSiliconEntries>(g->av1, buffer, directory)) continue;
        mmu_free<VeriSiliconEntries>(g->av1, directory);
        return kIOReturnNoMemory;
    }
    dsb_sy();
    client->av1 = directory + 1u;
    return kIOReturnSuccess;
}

IOReturn av1_run(const void *owner, const vdec_av1_job &job, vdec_av1_result &result) noexcept {
    const FairTurn lock(g_av1_lock);
    const Client *client = client_of(owner);
    if (!client || client->av1 == 0u) return kIOReturnNotOpen;
    const uint64_t began = now_usec();
    const bool ended = av1::run(g->av1.pa + uint64_t{client->av1 - 1u} * kPageBytes, job.reg,
                                VDEC_AV1_REGISTERS, result.status);
    result.microseconds = static_cast<uint32_t>(now_usec() - began);
    return ended ? kIOReturnSuccess : kIOReturnIOError;
}

/* ---- the service ---- */

constexpr uint32_t kClientSize = 0x200u;
CustomMetaClass g_client_meta{};
bool g_ready = false;
uint64_t *g_client_vptr = nullptr;
void (*g_client_base_dtor)(void *) = nullptr;

const OSMetaClass *client_meta(const void *) noexcept {
    return g_client_meta.as_meta();
}
OSObject *no_alloc(const OSMetaClass *) noexcept {
    return nullptr;
}

void client_dtor1(void *self) noexcept {
    client_gone(self);
    if (g_client_base_dtor) g_client_base_dtor(self);
}
void client_dtor0(void *self) noexcept {
    client_dtor1(self);
    kpi_IOFreeData(self, kClientSize);
}
IOReturn client_close(void *self) noexcept {
    client_gone(self);
    kpi_IOService_terminate(static_cast<IOService *>(self), 0u);
    return kIOReturnSuccess;
}
IOReturn client_memory(void *self, uint32_t type, IOOptionBits *options,
                       IOMemoryDescriptor **memory) noexcept {
    if (!options || !memory) return kIOReturnBadArgument;
    const FairTurn lock(g_lock);
    const Buffer *buffer = buffer_of(self, type);
    if (!buffer) return kIOReturnNotFound;
    kpi_OSObject_retain(reinterpret_cast<const OSObject *>(buffer->memory.memory));
    *memory = buffer->memory.memory;
    *options = 0u; /* the cache mode is the caller's */
    return kIOReturnSuccess;
}

template <typename T> bool input(const IOExternalMethodArguments &args, T &value) noexcept {
    if (!args.structureInput || args.structureInputSize != sizeof(T)) return false;
    mem_copy(&value, args.structureInput, sizeof(T));
    return true;
}
template <typename T> bool has_output(const IOExternalMethodArguments &args) noexcept {
    return args.structureOutput && args.structureOutputSize == sizeof(T);
}
template <typename T>
IOReturn output(IOExternalMethodArguments &args, const T &value, IOReturn result) noexcept {
    if (result == kIOReturnSuccess) mem_copy(args.structureOutput, &value, sizeof(T));
    return result;
}

IOReturn client_method(void *self, uint32_t selector, IOExternalMethodArguments *arguments,
                       IOExternalMethodDispatch *, OSObject *, void *) noexcept {
    if (!arguments) return kIOReturnBadArgument;
    IOExternalMethodArguments &args = *arguments;
    vdec_buffer buffer{};
    switch (selector) {
    case VDEC_INFO: {
        if (!has_output<vdec_info>(args)) return kIOReturnBadArgument;
        const FairTurn lock(g_lock);
        return output(args, vdec_info{g_core.rd32(kRegs), kCoreMhz}, kIOReturnSuccess);
    }
    case VDEC_BUFFER_CREATE: {
        if (!input(args, buffer) || !has_output<vdec_buffer>(args) || buffer.size == 0u ||
            buffer.size > kMostBytes)
            return kIOReturnBadArgument;
        Surface memory{};
        if (!mali::memory_borrow((buffer.size + 0x3fffu) & ~0x3fffull, (buffer.flags & VDEC_CACHED) != 0u,
                                 memory))
            return kIOReturnNoMemory;
        const IOReturn result = buffer_add(self, memory, buffer);
        return output(args, buffer, result);
    }
    case VDEC_BUFFER_IMPORT: {
        vdec_import import{};
        Surface memory{};
        if (!input(args, import) || !has_output<vdec_buffer>(args)) return kIOReturnBadArgument;
        if (!mali::surface_open(import.surface, static_cast<uint32_t>(kpi_proc_selfpid()), memory))
            return kIOReturnNotFound;
        const IOReturn result = buffer_add(self, memory, buffer);
        return output(args, buffer, result);
    }
    case VDEC_BUFFER_DESTROY: {
        if (!input(args, buffer)) return kIOReturnBadArgument;
        const ScopedAll all;
        Buffer *found = buffer_of(self, buffer.handle);
        const Client *client = client_of(self);
        if (!found || !client) return kIOReturnNotFound;
        buffer_free(*found, *client);
        return kIOReturnSuccess;
    }
    case VDEC_RUN: {
        vdec_job job;
        vdec_result result{};
        if (!input(args, job) || !has_output<vdec_result>(args)) return kIOReturnBadArgument;
        const IOReturn ran = run(self, job, result);
        return output(args, result, ran);
    }
    case VDEC_UNPACK: {
        vdec_unpack job{};
        return input(args, job) ? unpack(self, job) : kIOReturnBadArgument;
    }
    case VDEC_AV1_OPEN: {
        if (!has_output<vdec_info>(args)) return kIOReturnBadArgument;
        const IOReturn opened = av1_open(self);
        return output(args, vdec_info{av1::hardware(), av1::mhz()}, opened);
    }
    case VDEC_AV1_RUN: {
        vdec_av1_job job;
        vdec_av1_result result{};
        if (!input(args, job) || !has_output<vdec_av1_result>(args)) return kIOReturnBadArgument;
        const IOReturn ran = av1_run(self, job, result);
        return output(args, result, ran);
    }
    default:
        return kIOReturnUnsupported;
    }
}

} // namespace

IOReturn open_client(void *self, task_t task, void *security, uint32_t type, OSDictionary *properties,
                     IOUserClient **handler) noexcept {
    if (!handler) return kIOReturnBadArgument;
    if (!__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE)) return kIOReturnUnsupported;
    void *memory = kpi_IOMallocData(kClientSize);
    if (!memory) return kIOReturnNoMemory;
    mem_zero(memory, kClientSize);
    kpi_IOUserClient_ctor(memory, g_client_meta.as_meta());
    install_vptr(memory, g_client_vptr);
    kpi_OSMetaClass_instanceConstructed(g_client_meta.as_meta());
    auto *client = static_cast<IOService *>(memory);
    if (!kpi_IOUserClient_initWithTask4(memory, task, security, type, properties) ||
        !kpi_IOService_attach(client, static_cast<IOService *>(self)) ||
        !kpi_IOService_start(client, static_cast<IOService *>(self))) {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(memory));
        return kIOReturnError;
    }
    if (const IOReturn opened = client_open(memory); opened != kIOReturnSuccess) {
        kpi_IOService_terminate(client, 0u);
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(memory));
        return opened;
    }
    *handler = static_cast<IOUserClient *>(memory);
    return kIOReturnSuccess;
}

bool start() noexcept {
    uint32_t on = 0u;
    if (!kpi_PE_parse_boot_argn("malum_vdec", &on, sizeof(on)) || on != 1u) return false;
    g_nap = kpi_IOLockAlloc();
    g = static_cast<State *>(kpi_IOMallocData(sizeof(State)));
    if (!g_lock.init() || !g_unpack_lock.init() || !g_av1_lock.init() || !g_nap || !g ||
        !g_core.map(kCorePhys, 0x1000u) || !g_pmu.map(kPmuPhys, 0x400u) || !g_cru.map(kCruPhys, 0x1000u) ||
        !g_table_memory.alloc(kTables * kPageBytes, 0x4000u)) {
        klog("[MALUM-VDEC] no memory\n");
        return false;
    }
    kpi_bzero(g, sizeof(State));
    g->tables.words = g_table_memory.as<volatile uint32_t>();
    g->tables.pa = g_table_memory.phys;
    uint64_t av1 = 0u;
    if (kpi_PE_parse_boot_argn("malum_av1_tables", &av1, sizeof(av1)) && av1 != 0u) {
        if (av1 % kPageBytes != 0u || av1 + kTables * kPageBytes > 0xf0000000u ||
            !g_av1_tables.map(av1, kTables * kPageBytes)) {
            klog("[MALUM-VDEC] malum_av1_tables=0x%llx is not usable\n", av1);
        } else {
            g->av1.words = reinterpret_cast<volatile uint32_t *>(const_cast<uint8_t *>(g_av1_tables.raw()));
            g->av1.pa = av1;
            g->av1.used[0] = 1u; /* the list of directories (av1_rk3588.cpp) */
        }
    }

    void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool ok =
        g_client_meta.init(VDEC_CLIENT_CLASS, &kpi_gMetaClass_IOUserClient, kClientSize, no_alloc);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    g_client_vptr = clone_vtable(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient);
    if (!ok || !g_client_vptr) return false;
    g_client_base_dtor = reinterpret_cast<void (*)(void *)>(g_client_vptr[kpi::kSlotDtorD1]);
    set_vslot(g_client_vptr, kpi::kSlotDtorD1, client_dtor1);
    set_vslot(g_client_vptr, kpi::kSlotDtorD0, client_dtor0);
    set_vslot(g_client_vptr, kpi::kSlotGetMetaClass, client_meta);
    set_vslot(g_client_vptr, kpi::kSlotUCClientClose, client_close);
    set_vslot(g_client_vptr, kpi::kSlotUCClientMemoryForType, client_memory);
    set_vslot(g_client_vptr, kpi::kSlotUCExternalMethod, client_method);
    __atomic_store_n(&g_ready, true, __ATOMIC_RELEASE);
    klog("[MALUM-VDEC] ready\n");
    return true;
}

} // namespace malum::vdec
