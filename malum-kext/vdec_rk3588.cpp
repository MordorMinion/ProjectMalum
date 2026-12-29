/* The RK3588's video decoder, the first of its two VDPU381 cores, for the programs that decode: one job after the other, whoever comes first.
 * What the registers mean is the program's business (Rockchip's MPP, Apache-2.0). It can only reach its own buffers.
 *
 * The hardware: rk3588_vdec_jobs.hpp. The programs and their memory: rk3588_vdec_space.hpp. Here is what is macOS's: locks, the
 * interrupt, and the service. The AV1 decoder and the 2D engine work for the same programs with the same buffers. */

#include "vdec_rk3588.hpp"
#include "av1_rk3588.hpp"
#include "fair_lock_kernel.hpp"
#include "irq_kernel.hpp"
#include "malum_platform.hpp"
#include "mali_surface.hpp"
#include "rga_rk3588.hpp"
#include "rk3588_env.hpp"
#include "rk3588_vdec_jobs.hpp"
#include "rk3588_vdec_space.hpp"
#include "vdec_mmu.hpp"
#include "vdec_uapi.h"
#include "vma2_kpi.hpp"

namespace malum::vdec {

namespace {

using platform::dsb_sy;

constexpr uint64_t kPmuPhys = 0xfd8d0000u, kCruPhys = 0xfd7c0000u, kCorePhys = 0xfdc38000u;
constexpr uint32_t kCoreMhz = 594u; /* for who asks: rk3588_vdec_power.hpp sets it */
constexpr uint32_t kLongestJobUs = 500000u;
constexpr uint64_t kMostBytes = 256ull << 20;

/* Memory of a program or macOS's, for rk3588_vdec_space.hpp */
struct Memory {
    mali::Surface surface;
    uint64_t bytes() const noexcept { return surface.size; }
    bool piece(uint64_t offset, uint64_t &pa, uint64_t &size) const noexcept {
        return mali::surface_piece(surface, offset, pa, size);
    }
    void close() noexcept { mali::surface_close(surface); }
};

/* The same buffers for the AV1 decoder, whose IOMMU finds no tables above 4 GiB: for programs that have asked for it */
struct Av1Space {
    Tables tables;           /* without words: malum_av1_tables is not there */
    uint32_t directory[32u]; /* of each client: 1 + its first table, 0: has not asked */
    bool map(uint32_t client, uint32_t address, const auto &memory) noexcept {
        return directory[client] == 0u ||
               map_memory<VeriSiliconEntries>(tables, directory[client] - 1u, address, memory);
    }
    void unmap(uint32_t client, uint32_t address, uint64_t bytes) noexcept {
        if (directory[client] != 0u)
            mmu_unmap<VeriSiliconEntries>(tables, directory[client] - 1u, address, bytes);
    }
    void gone(uint32_t client) noexcept {
        if (directory[client] != 0u) mmu_free<VeriSiliconEntries>(tables, directory[client] - 1u);
        directory[client] = 0u;
    }
};
using Programs = Space<Memory, Av1Space>;
static_assert(sizeof(Av1Space::directory) / sizeof(uint32_t) == Programs::kClients);

struct State {
    Programs programs;
    Jobs<MmioRegion> jobs;
};

struct DecoderEnv : KernelEnv {
    void publish() noexcept { dsb_sy(); }
};

MmioRegion g_av1_tables{};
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

/* In interrupt context */
void on_interrupt(OSObject *, void *, IOService *, int) noexcept {
    if (!__atomic_load_n(&g_alive, __ATOMIC_ACQUIRE)) return;
    const uint32_t status = g->jobs.acknowledge();
    dsb_sy();
    if (status != 0u) __atomic_store_n(&g_ended, status, __ATOMIC_RELEASE);
    g_interrupt.signal();
}

/* After a job that went wrong. If it fails, the memory of all programs stays where it is (keep_all()), and each new job tries again. */
void reset() noexcept {
    const ScopedMask mask;
    __atomic_store_n(&g_alive, false, __ATOMIC_RELEASE);
    DecoderEnv env;
    if (const char *what = g->jobs.restart(env)) klog("[MALUM-VDEC] no restart: %s\n", what);
    __atomic_store_n(&g_alive, g->jobs.powered(), __ATOMIC_RELEASE);
}

bool power_on() noexcept {
    if (g->jobs.broken()) reset();
    if (g->jobs.powered() || g->jobs.broken()) return g->jobs.powered();
    DecoderEnv env;
    if (const char *what = g->jobs.power_on(env)) {
        klog("[MALUM-VDEC] off: %s\n", what);
        return false;
    }
    __atomic_store_n(&g_alive, true, __ATOMIC_RELEASE);
    /* Only now: before, a line that is high by chance could not be silenced. */
    if (!g_line && g_interrupt.enable())
        g_line = take_interrupt("/arm-io/malum-vdec", 0, on_interrupt, nullptr);
    klog("[MALUM-VDEC] on, hardware 0x%x, %s\n", g->jobs.core.rd32(Jobs<MmioRegion>::kRegs),
         g_line ? "with an interrupt" : "without an interrupt");
    return true;
}

IOReturn buffer_add(const void *owner, Memory &memory, vdec_buffer &out) noexcept {
    const uint64_t bytes = memory.bytes();
    const ScopedAll all;
    const uint32_t handle = g->programs.add(owner, memory);
    dsb_sy();
    const Programs::Buffer *made = g->programs.buffer(owner, handle);
    if (!made) return kIOReturnNoMemory;
    out = {handle, 0u, bytes, made->address, 0u};
    return kIOReturnSuccess;
}

IOReturn client_open(const void *owner) noexcept {
    const ScopedAll all;
    if (!power_on()) return kIOReturnNotReady;
    (void)rga::start(); /* without it, VDEC_UNPACK is not supported */
    switch (g->programs.open(owner)) {
    case Programs::Opened::yes:
        return kIOReturnSuccess;
    case Programs::Opened::too_many:
        return kIOReturnBusy;
    case Programs::Opened::no_memory:
        break;
    }
    return kIOReturnNoMemory;
}

/* True: one of the three may still write to the memory of its last job, so none is given back. Else all are quiet now. For who has
 * ScopedAll. */
bool keep_all() noexcept {
    if (g->jobs.broken()) reset();
    const bool av1 = av1::quiet(), engine = rga::quiet();
    return g->jobs.broken() || !av1 || !engine;
}

void client_gone(const void *owner) noexcept {
    const ScopedAll all;
    if (!g->programs.client(owner)) return;
    if (keep_all()) {
        g->programs.keep(owner);
        klog("[MALUM-VDEC] a decoder or the 2D engine does not stop: a program's buffers are kept\n");
        return;
    }
    g->programs.close(owner);
    dsb_sy();
}

void short_nap() noexcept {
    uint64_t nap = 0u;
    kpi_nanoseconds_to_absolutetime(150000u, &nap);
    const platform::ScopedIoLock lock(g_nap);
    (void)kpi_IOLockSleepDeadline(g_nap, &g_nap, kpi_mach_absolute_time() + nap, 0u);
}

/* A job takes some milliseconds: sleep until the interrupt. Without one, look and sleep a little in turns; the same for good after
 * kMissed jobs that ended without telling. The job's status, or 0 if it did not end. */
uint32_t wait_for_job() noexcept {
    constexpr uint32_t kLongNapUs = 20000u, kMissed = 3u;
    const uint64_t began = now_usec();
    for (;;) {
        const uint32_t ticket = g_interrupt.ticket();
        if (const uint32_t status = __atomic_load_n(&g_ended, __ATOMIC_ACQUIRE)) return status;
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
        if (const uint32_t status = __atomic_load_n(&g_ended, __ATOMIC_ACQUIRE)) return status;
        if (const uint32_t status = g->jobs.take_status()) {
            if (told && ++g_missed == kMissed) klog("[MALUM-VDEC] no interrupts: looking instead\n");
            return status;
        }
        if (late) return 0u;
    }
}

IOReturn run(const void *owner, const vdec_job &job, vdec_result &result) noexcept {
    const FairTurn lock(g_lock);
    const Programs::Client *client = g->programs.client(owner);
    if (!client) return kIOReturnNotOpen;
    if (!power_on()) return kIOReturnNotReady;
    DecoderEnv env;
    __atomic_store_n(&g_ended, 0u, __ATOMIC_RELEASE);
    const uint64_t began = now_usec();
    if (g->jobs.begin(g->programs.table(*client), job, env) != Jobs<MmioRegion>::Began::yes) {
        reset();
        klog("[MALUM-VDEC] the IOMMU does not answer\n");
        return kIOReturnIOError;
    }
    const uint32_t status = wait_for_job();
    g->jobs.result(status, result);
    result.microseconds = static_cast<uint32_t>(now_usec() - began);
    if (Jobs<MmioRegion>::good(status)) return kIOReturnSuccess;
    static uint32_t told;
    if (told < 40u) {
        ++told;
        klog("[MALUM-VDEC] a job %s: status 0x%x\n", status != 0u ? "failed" : "did not end", status);
        for (uint32_t mmu : Jobs<MmioRegion>::kMmu)
            if (const iommu::Fault fault = iommu::take_fault(g->jobs.core, mmu); fault.page || fault.bus)
                klog("[MALUM-VDEC] IOMMU 0x%x: %s at 0x%x\n", mmu, fault.page ? "no page" : "a bus error",
                     fault.address);
    }
    reset();
    return status != 0u ? kIOReturnSuccess : kIOReturnIOError; /* the status tells of errors in the stream */
}

IOReturn unpack(const void *owner, const vdec_unpack &job) noexcept {
    const rga::Picture from{job.from_luma, job.from_chroma, job.from_stride},
        to{job.to_luma, job.to_chroma, job.to_stride};
    if (!rga::possible(from, to, job.width, job.height)) return kIOReturnUnsupported;
    const FairTurn lock(g_unpack_lock);
    const Programs::Client *client = g->programs.client(owner);
    if (!client) return kIOReturnNotOpen;
    return rga::unpack(g->programs.table(*client), from, to, job.width, job.height) ? kIOReturnSuccess
                                                                                    : kIOReturnUnsupported;
}

/* Tables in the AV1 decoder's form for all that the program has */
IOReturn av1_open(const void *owner) noexcept {
    const ScopedAll all;
    const Programs::Client *client = g->programs.client(owner);
    if (!client) return kIOReturnNotOpen;
    Av1Space &av1 = g->programs.other();
    const uint32_t number = g->programs.number(*client);
    if (!av1.tables.words || !av1::start(av1.tables.words, av1.tables.pa)) return kIOReturnUnsupported;
    if (av1.directory[number] != 0u) return kIOReturnSuccess;
    const uint32_t directory = table_take(av1.tables);
    if (directory == kTables) return kIOReturnNoMemory;
    av1.directory[number] = directory + 1u;
    const bool ok = g->programs.each(owner, [&](const Programs::Buffer &buffer) {
        return av1.map(number, buffer.address, buffer.memory);
    });
    if (!ok) av1.gone(number);
    dsb_sy();
    return ok ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn av1_run(const void *owner, const vdec_av1_job &job, vdec_av1_result &result) noexcept {
    const FairTurn lock(g_av1_lock);
    const Programs::Client *client = g->programs.client(owner);
    Av1Space &av1 = g->programs.other();
    const uint32_t directory = client ? av1.directory[g->programs.number(*client)] : 0u;
    if (directory == 0u) return kIOReturnNotOpen;
    const uint64_t began = now_usec();
    const bool ended = av1::run(av1.tables.pa + uint64_t{directory - 1u} * kPageBytes, job.reg,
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
    const Programs::Buffer *buffer = g->programs.buffer(self, type);
    if (!buffer) return kIOReturnNotFound;
    kpi_OSObject_retain(reinterpret_cast<const OSObject *>(buffer->memory.surface.memory));
    *memory = buffer->memory.surface.memory;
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
        return output(args, vdec_info{g->jobs.core.rd32(Jobs<MmioRegion>::kRegs), kCoreMhz},
                      kIOReturnSuccess);
    }
    case VDEC_BUFFER_CREATE: {
        if (!input(args, buffer) || !has_output<vdec_buffer>(args) || buffer.size == 0u ||
            buffer.size > kMostBytes)
            return kIOReturnBadArgument;
        Memory memory{};
        if (!mali::memory_borrow((buffer.size + 0x3fffu) & ~0x3fffull, (buffer.flags & VDEC_CACHED) != 0u,
                                 memory.surface))
            return kIOReturnNoMemory;
        const IOReturn result = buffer_add(self, memory, buffer);
        return output(args, buffer, result);
    }
    case VDEC_BUFFER_IMPORT: {
        vdec_import import{};
        Memory memory{};
        if (!input(args, import) || !has_output<vdec_buffer>(args)) return kIOReturnBadArgument;
        if (!mali::surface_open(import.surface, static_cast<uint32_t>(kpi_proc_selfpid()), memory.surface))
            return kIOReturnNotFound;
        const IOReturn result = buffer_add(self, memory, buffer);
        return output(args, buffer, result);
    }
    case VDEC_BUFFER_DESTROY: {
        if (!input(args, buffer)) return kIOReturnBadArgument;
        const ScopedAll all;
        if (!g->programs.buffer(self, buffer.handle)) return kIOReturnNotFound;
        if (keep_all()) return kIOReturnBusy;
        const bool removed = g->programs.remove(self, buffer.handle);
        dsb_sy();
        return removed ? kIOReturnSuccess : kIOReturnNotFound;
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
        !g_table_memory.alloc(kTables * kPageBytes, 0x4000u)) {
        klog("[MALUM-VDEC] no memory\n");
        return false;
    }
    kpi_bzero(g, sizeof(State));
    g->programs.begin(g_table_memory.as<volatile uint32_t>(), g_table_memory.phys);
    if (!g->jobs.core.map(kCorePhys, 0x1000u) || !g->jobs.pmu.map(kPmuPhys, 0x10000u) ||
        !g->jobs.cru.map(kCruPhys, 0x1000u)) {
        klog("[MALUM-VDEC] no registers\n");
        return false;
    }
    uint64_t av1 = 0u;
    if (kpi_PE_parse_boot_argn("malum_av1_tables", &av1, sizeof(av1)) && av1 != 0u) {
        if (av1 % kPageBytes != 0u || av1 + kTables * kPageBytes > 0xf0000000u ||
            !g_av1_tables.map(av1, kTables * kPageBytes)) {
            klog("[MALUM-VDEC] malum_av1_tables=0x%llx is not usable\n", av1);
        } else {
            g->programs.other().tables.words =
                reinterpret_cast<volatile uint32_t *>(const_cast<uint8_t *>(g_av1_tables.raw()));
            g->programs.other().tables.pa = av1;
            g->programs.other().tables.used[0] = 1u; /* the list of directories (av1_rk3588.cpp) */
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
