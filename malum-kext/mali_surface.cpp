#include "mali_surface.hpp"

namespace malum::mali {

namespace {

constexpr uint64_t kPage = 0x1000u, kMaxSize = 256ULL << 20;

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

bool surface_open(uint32_t id, uint32_t pid, Surface &out) noexcept {
    IOSurfaceRoot *root = surface_root();
    void *process = root ? kpi_proc_find(static_cast<int32_t>(pid)) : nullptr;
    if (!process) return false;
    IOSurface *surface = kpi_IOSurfaceRoot_lookupSurface(root, id, kpi_proc_task(process));
    (void)kpi_proc_rele(process);
    if (!surface) return false;
    out = {surface, kpi_IOSurface_getMemoryDescriptor(surface), 0u, false};
    if (out.memory) out.size = kpi_IOMemoryDescriptor_getLength(out.memory);
    if (out.size == 0u || out.size % kPage != 0u || out.size > kMaxSize ||
        kpi_IOGeneralMemoryDescriptor_prepare(out.memory, kIODirectionInOut) != kIOReturnSuccess) {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(surface));
        return false;
    }
    uint64_t offset = 0u, pa = 0u, size = 0u;
    while (offset < out.size && surface_piece(out, offset, pa, size))
        offset += size;
    if (offset == out.size && clean_caches(out)) return true;
    surface_close(out);
    return false;
}

bool memory_open(uint64_t address, uint64_t size, bool read_only, Surface &out) noexcept {
    constexpr uint64_t kProgramPage = 0x4000u;
    const IODirection direction = read_only ? kIODirectionOut : kIODirectionInOut;
    if (size == 0u || size > kMaxSize || (address | size) % kProgramPage != 0u || address + size < address)
        return false;
    out = {nullptr, kpi_IOMemoryDescriptor_withAddressRange(address, size, direction, kpi_current_task()),
           size, read_only};
    if (!out.memory) return false;
    if (kpi_IOGeneralMemoryDescriptor_prepare(out.memory, direction) != kIOReturnSuccess) {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(out.memory));
        return false;
    }
    uint64_t offset = 0u, pa = 0u, piece = 0u;
    while (offset < size && surface_piece(out, offset, pa, piece))
        offset += piece;
    if (offset == size) return true;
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

} // namespace malum::mali
