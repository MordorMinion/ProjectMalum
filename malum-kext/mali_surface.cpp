#include "mali_surface.hpp"
#include "mali_writing.hpp"
#include "malum_platform.hpp"

namespace malum::mali {

namespace {

constexpr uint64_t kPage = 0x1000u, kMaxSize = 256ULL << 20, kMaxBorrowed = 1ULL << 30;
constexpr size_t kBorrowedPage = 0x4000u;

IOSurfaceRoot *surface_root() noexcept {
    static IOSurfaceRoot *root = nullptr; /* two callers at once find the same one */
    if (root) return root;
    OSDictionary *match = kpi_IOService_serviceMatching("IOSurfaceRoot", nullptr);
    if (!match) return nullptr;
    root = reinterpret_cast<IOSurfaceRoot *>(kpi_IOService_copyMatchingService(match));
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(match));
    return root;
}

/* The GPU does not see the CPU's caches: what they still hold must not land on top of its pixels later. */
bool clean_caches(const Surface &surface) noexcept {
    constexpr uint32_t kCached = 0x300u;
    IOMemoryMap *map = kpi_IOMemoryDescriptor_map(surface.memory, kCached);
    const uintptr_t va = map ? kpi_IOMemoryMap_getVirtualAddress(map) : 0u;
    if (va != 0u) cpu_cache_clean_inv(reinterpret_cast<void *>(va), surface.size);
    if (map) kpi_OSObject_release(reinterpret_cast<const OSObject *>(map));
    return va != 0u;
}

} // namespace

bool surface_piece(const Surface &surface, uint64_t offset, uint64_t &pa, uint64_t &size) noexcept {
    IOByteCount length = 0u;
    pa = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(surface.memory, offset, &length, 0u);
    size = length < surface.size - offset ? length : surface.size - offset;
    return pa != 0u && size != 0u && (pa | size) % kPage == 0u;
}

namespace {

/* Keep the pages in place; false, and all is given back, unless they can all be mapped. */
bool wire(Surface &memory, IODirection direction) noexcept {
    if (kpi_IOGeneralMemoryDescriptor_prepare(memory.memory, direction) != kIOReturnSuccess) {
        kpi_OSObject_release(memory.surface ? reinterpret_cast<const OSObject *>(memory.surface)
                                            : reinterpret_cast<const OSObject *>(memory.memory));
        memory = {};
        return false;
    }
    uint64_t offset = 0u, pa = 0u, piece = 0u;
    while (offset < memory.size && surface_piece(memory, offset, pa, piece))
        offset += piece;
    if (offset == memory.size) return true;
    surface_close(memory);
    return false;
}

/* Takes over a reference to the surface. */
bool surface_take(IOSurface *surface, Surface &out) noexcept {
    out = {surface, kpi_IOSurface_getMemoryDescriptor(surface), 0u, false, false};
    if (out.memory) out.size = kpi_IOMemoryDescriptor_getLength(out.memory);
    if (out.size == 0u || out.size % kPage != 0u || out.size > kMaxSize) {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(surface));
        out = {};
        return false;
    }
    return wire(out, kIODirectionInOut);
}

} // namespace

bool surface_open(uint32_t id, uint32_t pid, Surface &out) noexcept {
    IOSurfaceRoot *root = surface_root();
    void *process = root ? kpi_proc_find(static_cast<int32_t>(pid)) : nullptr;
    if (!process) return false;
    IOSurface *surface = kpi_IOSurfaceRoot_lookupSurface(root, id, kpi_proc_task(process));
    (void)kpi_proc_rele(process);
    if (!surface) return false;
    if (!surface_take(surface, out)) return false;
    if (clean_caches(out)) return true;
    surface_close(out);
    return false;
}

bool surface_hold(IOSurface *surface, Surface &out) noexcept {
    kpi_OSObject_retain(reinterpret_cast<const OSObject *>(surface));
    return surface_take(surface, out);
}

bool memory_open(uint64_t address, uint64_t size, bool read_only, Surface &out) noexcept {
    constexpr uint64_t kProgramPage = 0x4000u;
    const IODirection direction = read_only ? kIODirectionOut : kIODirectionInOut;
    if (size == 0u || size > kMaxSize || (address | size) % kProgramPage != 0u || address + size < address)
        return false;
    out = {nullptr, kpi_IOMemoryDescriptor_withAddressRange(address, size, direction, kpi_current_task()),
           size, read_only, false};
    if (!out.memory) return false;
    return wire(out, direction);
}

bool memory_borrow(uint64_t size, bool cached, Surface &out) noexcept {
    /* IOBufferMemoryDescriptor.h: kIOMemoryPageable, kIOMemoryKernelUserShared. Pageable memory is not the kernel's own, of
     * which there is little, and prepare() keeps it in place. Without a task it is not mapped anywhere yet. */
    constexpr IOOptionBits kPageable = 0x20u, kShared = 0x10000u, kWriteCombined = 0x400u;
    if (size == 0u || size > kMaxBorrowed) return false;
    out = {nullptr,
           reinterpret_cast<IOMemoryDescriptor *>(kpi_IOBufferMemoryDescriptor_inTaskWithOptions(
               nullptr, kIODirectionInOut | kPageable | kShared | (cached ? 0u : kWriteCombined), size,
               kBorrowedPage)),
           size, false, true};
    if (!out.memory || !wire(out, kIODirectionInOut)) return false;
    if (!cached || clean_caches(out)) return true;
    surface_close(out);
    return false;
}

void surface_close(Surface &surface) noexcept {
    (void)kpi_IOGeneralMemoryDescriptor_complete(surface.memory,
                                                 surface.read_only ? kIODirectionOut : kIODirectionInOut);
    /* The descriptor of program memory is ours, that of a surface belongs to it. */
    kpi_OSObject_release(surface.surface ? reinterpret_cast<const OSObject *>(surface.surface)
                                         : reinterpret_cast<const OSObject *>(surface.memory));
    surface = {};
}

namespace {

constexpr uint32_t kThreadUnint = 0u;
constexpr uint32_t kLongestWaitUs = 100000u;
constexpr IOReturn kIOReturnTimeout = static_cast<IOReturn>(0xe00002d6u); /* IOKit/IOReturn.h */
Writing g_writing{};
Displayed g_displayed{};

IOLock *writing_lock() noexcept {
    static IOLock *lock = nullptr;
    if (IOLock *have = __atomic_load_n(&lock, __ATOMIC_ACQUIRE)) return have;
    IOLock *made = kpi_IOLockAlloc(), *none = nullptr;
    if (!made || __atomic_compare_exchange_n(&lock, &none, made, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return made;
    kpi_IOLockFree(made);
    return none;
}

/* May the program that calls use that surface? */
bool has_surface(uint32_t id) noexcept {
    IOSurfaceRoot *root = surface_root();
    void *process = root ? kpi_proc_find(kpi_proc_selfpid()) : nullptr;
    if (!process) return false;
    IOSurface *surface = kpi_IOSurfaceRoot_lookupSurface(root, id, kpi_proc_task(process));
    (void)kpi_proc_rele(process);
    if (surface) kpi_OSObject_release(reinterpret_cast<const OSObject *>(surface));
    return surface != nullptr;
}

} // namespace

IOReturn surface_writing(uintptr_t owner, uint32_t surface, mali_writing_step step) noexcept {
    const bool begins = step != MALI_WRITING_ENDS;
    IOLock *lock = writing_lock();
    if (!lock) return kIOReturnNoMemory;
    if (step == MALI_WRITING_BEGINS_DISPLAYED) {
        /* the window server's, for which malum_gpud draws: no other program may hold up the display */
        if (kpi_kauth_getuid() != 0u) return kIOReturnNotPrivileged;
    } else if (begins && !has_surface(surface)) {
        return kIOReturnNotFound;
    }
    const platform::ScopedIoLock guard(lock);
    if (step == MALI_WRITING_BEGINS_DISPLAYED && !g_displayed.has(surface)) return kIOReturnNotFound;
    if (begins) return g_writing.begin(owner, surface) ? kIOReturnSuccess : kIOReturnBusy;
    if (!g_writing.end(owner, surface)) return kIOReturnNotFound;
    kpi_IOLockWakeup(lock, &g_writing, false);
    return kIOReturnSuccess;
}

IOReturn surface_wait(const uint32_t *surfaces, uint32_t count, uint32_t timeout_us) noexcept {
    IOLock *lock = writing_lock();
    if (!lock) return kIOReturnNoMemory;
    uint64_t delta = 0u;
    kpi_nanoseconds_to_absolutetime((timeout_us < kLongestWaitUs ? timeout_us : kLongestWaitUs) * 1000ull,
                                    &delta);
    const uint64_t deadline = kpi_mach_absolute_time() + delta;
    const platform::ScopedIoLock guard(lock);
    while (g_writing.any(surfaces, count)) {
        if (kpi_mach_absolute_time() >= deadline) return kIOReturnTimeout;
        (void)kpi_IOLockSleepDeadline(lock, &g_writing, deadline, kThreadUnint);
    }
    return kIOReturnSuccess;
}

void surface_displayed(uint32_t surface) noexcept {
    IOLock *lock = writing_lock();
    if (!lock) return;
    const platform::ScopedIoLock guard(lock);
    g_displayed.add(surface);
}

void surface_writer_gone(uintptr_t owner) noexcept {
    IOLock *lock = writing_lock();
    if (!lock) return;
    const platform::ScopedIoLock guard(lock);
    g_writing.drop(owner);
    kpi_IOLockWakeup(lock, &g_writing, false);
}

} // namespace malum::mali
