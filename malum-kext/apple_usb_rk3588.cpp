/* Apple's USB stack on the RK3588: DWC3 controllers that the bootloader left running, boot-args malum_xhci_bar and
 * malum_xhci_bar2, with malum_usb=apple.
 *
 * Their interrupts are lines of the GIC. They do not see the CPU's caches, and take only 32-bit DMA addresses
 * (HCCPARAMS1.AC64 = 0), but macOS has no memory below 4 GiB here (pack_rk3588.py --high-memory). Apple's
 * AppleUSBHostControllerDMACommand can copy the data of a transfer when the controller cannot reach it. AppleUSBXHCI only uses
 * it with an IOMMU, so it gets one here, with a check of the addresses. The copies, and the driver's rings and contexts, are
 * in the 64 MiB at boot-arg malum_usb_dma, which macOS does not manage.
 *
 * build_malum_kext.py --apple-usb --nvme-only redirects these kernelcache sites here:
 *   - AppleUSBXHCIRequestPool::allocateDMACommand -> malum_apple_usb_command
 *   - AppleUSBHostControllerDMACommand::createCopyBuffer -> malum_apple_usb_copy_buffer, and ::synchronize, which copies
 *     -> malum_apple_usb_synchronize
 *   - AppleUSBXHCI's and AppleUSBXHCIPCI's GOT imports of the DMA buffer allocator -> malum_apple_usb_dma_buffer
 *   - the USB kexts' GOT imports of OutputHost64 -> malum_apple_usb_output_host64 */

#include "apple_usb.hpp"
#include "apple_usb_bridge.hpp"
#include "apple_usb_cache.hpp"
#include "apple_usb_port.hpp"
#include "malum_platform.hpp"
#include "page_map.hpp"
#include "vma2_kpi.hpp"
#include "xhci_handoff.hpp"

extern "C" {
bool kpi_IODMACommand_OutputHost64(void *target, uint64_t address, uint64_t length, void *segments,
                                   uint32_t index);
uint64_t kpi_IOMemoryDescriptor_getPhysicalAddress(void *md);
void *kpi_AppleUSBHostDMABufferMemoryDescriptor_inTaskWithOptions(void *task, uint32_t options,
                                                                  size_t capacity, size_t alignment,
                                                                  uint32_t address_bits, void *mapper);
bool kpi_IOGeneralMemoryDescriptor_initWithOptions(void *md, void *ranges, uint32_t count, uint32_t offset,
                                                   malum::task_t task, uint32_t options, void *mapper);
extern malum::task_t kpi_kernel_task;
extern const uint64_t kpi_vtable_IOBufferMemoryDescriptor[];
extern const uint64_t kpi_vtable_AppleUSBHostDMABufferMemoryDescriptor[];
uintptr_t kpi_ml_static_ptovirt(uint64_t paddr);
void *kpi_AppleUSBHostControllerDMACommand_withService(void *out_segment, void *usable, void *controller,
                                                       uint32_t mapping_options, void *ref_con);
malum::IOReturn malum_apple_usb_synchronize_body(void *command, uint32_t direction);
}

namespace malum::apple_usb {
namespace {

constexpr uint64_t kDramStart = 0x100000000ULL; /* macOS's memory with --high-memory */
constexpr uint64_t kDramEnd = 0x400000000ULL;
constexpr uint32_t kPage = 0x4000u;
/* The area: rings and contexts, which both sides touch at any time, then the copies of data. */
constexpr uint32_t kRingBytes = 8u << 20, kCopyBytes = 56u << 20;
constexpr uint32_t kRingUnit = 0x1000u;
constexpr uint32_t kMapAnywhere = 1u, kMapWriteCombined = 0x400u, kMapCached = 0x300u;
constexpr uint32_t kMemoryTypePhysical = 0x20u, kMemoryAsReference = 0x100u, kMemoryMapperNone = 0x800u;
constexpr uint32_t kMaxRuntimeOffset = 0xffdcu; /* interrupter 0 must fit the 64 KiB mapping */

struct Controller {
    MmioRegion mmio;
    uint64_t phys;
    uint32_t intid;
    bool online, started;
};
Controller g_hc[kFunctions];

struct AddressRange {
    uint64_t address, length;
};
/* A descriptor for a copy. It is made once and points to other memory each time. */
struct Copy {
    IOBufferMemoryDescriptor *md;
    uint32_t first, count; /* pages; count 0: it has none */
};

IOLock *g_lock;
uint64_t g_area;                   /* its physical address */
uintptr_t g_rings_va, g_copies_va; /* 0: not there */
PageMap<kRingBytes / kRingUnit> g_rings;
PageMap<kCopyBytes / kPage> g_copies;
Copy g_copy[512];
uint64_t *g_copy_vptr, *g_ring_vptr;
uint32_t g_refused;

uint64_t arg(const char *name) noexcept {
    uint64_t value = 0u;
    return kpi_PE_parse_boot_argn(name, &value, sizeof(value)) ? value : 0u;
}

uint32_t intid_of(uint64_t phys) noexcept {
    switch (phys) {
    case 0xfc000000u:
        return 32u + 220u; /* USB3OTG_0 */
    case 0xfc400000u:
        return 32u + 221u; /* USB3OTG_1 */
    case 0xfcd00000u:
        return 32u + 222u; /* USB3OTG_2 */
    default:
        return 0u;
    }
}

/* ---- the memory below 4 GiB ---- */

uintptr_t map_ram(uint64_t pa, uint64_t size, uint32_t cache) noexcept {
    IOMemoryDescriptor *md = kpi_IOMemoryDescriptor_withPhysicalAddress(pa, size, kIODirectionInOut);
    IOMemoryMap *map = md ? kpi_IOMemoryDescriptor_map(md, kMapAnywhere | cache) : nullptr;
    return map ? kpi_IOMemoryMap_getVirtualAddress(map) : 0u;
}

/* Is it mapped write-back? The kernel decides by the address, and does not know this memory. */
bool cacheable(uintptr_t va) noexcept {
    uint64_t par;
    __asm__ volatile("at s1e1r, %1\nisb\nmrs %0, par_el1" : "=r"(par) : "r"(va) : "memory");
    return (par & 1u) == 0u && par >> 56 == 0xffu;
}

/* The address of the memory that retarget() gave a descriptor, for getBytesNoCopy() */
void *bytes_of(void *md) noexcept {
    const uint64_t at = kpi_IOMemoryDescriptor_getPhysicalAddress(md) - g_area;
    if (at < kRingBytes) return reinterpret_cast<void *>(g_rings_va + at);
    return at < kRingBytes + kCopyBytes ? reinterpret_cast<void *>(g_copies_va + (at - kRingBytes)) : nullptr;
}
void *bytes_from(void *md, uint64_t start, uint64_t length) noexcept {
    const uint64_t size = kpi_IOMemoryDescriptor_getLength(static_cast<IOMemoryDescriptor *>(md));
    if (start > size || length > size - start) return nullptr;
    void *bytes = bytes_of(md);
    return bytes ? static_cast<uint8_t *>(bytes) + start : nullptr;
}

/* Point an IOBufferMemoryDescriptor to other memory. Its own stays with it, unused, until it is freed. So does its only
 * range, IOMemoryDescriptor::_ranges at +96 (apple_usb_patches.check_descriptor_layout), which free() expects to find. */
bool retarget(void *md, const uint64_t *vptr, uint64_t pa, uint64_t length, uint32_t direction) noexcept {
    auto *range = *reinterpret_cast<AddressRange **>(static_cast<uint8_t *>(md) + 96);
    if (!range) return false;
    *range = {pa, length};
    constexpr uint32_t kOptions = kMemoryTypePhysical | kMemoryAsReference | kMemoryMapperNone;
    if (!kpi_IOGeneralMemoryDescriptor_initWithOptions(md, range, 1u, 0u, nullptr, kOptions | direction,
                                                       nullptr))
        return false;
    install_vptr(md, vptr);
    return true;
}

void ring_free(void *md) noexcept {
    const uint64_t at = kpi_IOMemoryDescriptor_getPhysicalAddress(md) - g_area;
    const uint64_t size = kpi_IOMemoryDescriptor_getLength(static_cast<IOMemoryDescriptor *>(md));
    if (at < kRingBytes) {
        const platform::ScopedIoLock lock(g_lock);
        g_rings.give(static_cast<uint32_t>(at / kRingUnit),
                     static_cast<uint32_t>((size + kRingUnit - 1u) / kRingUnit));
    }
    const uint64_t *original = kpi_vtable_AppleUSBHostDMABufferMemoryDescriptor + 2;
    reinterpret_cast<void (*)(void *)>(original[kpi::kSlotFree])(md);
}

uint64_t *descriptor_vtable(const uint64_t *table, uint32_t slots) noexcept {
    uint64_t *vptr = clone_vtable(table, slots);
    if (!vptr) return nullptr;
    set_vslot(vptr, kpi::kSlotMdGetBytes, bytes_of);
    set_vslot(vptr, kpi::kSlotMdGetBytesRange, bytes_from);
    return vptr;
}

bool prepare_memory() noexcept {
    g_area = arg("malum_usb_dma");
    if (g_area == 0u || g_area % (1u << 20) != 0u || g_area + kRingBytes + kCopyBytes > kDramStart) {
        klog("[MALUM-AUSB] malum_usb_dma=0x%llx: 64 MiB below 4 GiB are needed\n", g_area);
        return false;
    }
    g_lock = kpi_IOLockAlloc();
    g_copy_vptr =
        descriptor_vtable(kpi_vtable_IOBufferMemoryDescriptor, kpi::kVtableSlotsIOBufferMemoryDescriptor);
    g_ring_vptr = descriptor_vtable(kpi_vtable_AppleUSBHostDMABufferMemoryDescriptor,
                                    kpi::kVtableSlotsAppleUSBHostDMABuffer);
    if (!g_lock || !g_copy_vptr || !g_ring_vptr) return false;
    set_vslot(g_ring_vptr, kpi::kSlotFree, ring_free);
    g_rings_va = map_ram(g_area, kRingBytes, kMapWriteCombined);
    g_copies_va = map_ram(g_area + kRingBytes, kCopyBytes, kMapCached);
    if (g_rings_va == 0u || g_copies_va == 0u) return false;
    if (!cacheable(g_copies_va)) {
        klog("[MALUM-AUSB] the memory for copies is not mapped cacheable\n");
        return false;
    }
    /* The bootloader wrote here through its caches. */
    dcache_clean_invalidate(g_copies_va, kCopyBytes);
    return true;
}

/* Copies whose command has let them go: only g_copy still holds them. */
void reclaim() noexcept {
    constexpr uint32_t kSlotGetRetainCount = kpi::kSlotGetMetaClass - 4u;
    for (Copy &copy : g_copy) {
        if (copy.count == 0u) continue;
        const auto *vtable = *reinterpret_cast<int (*const *const *)(const void *)>(copy.md);
        if (vtable[kSlotGetRetainCount](copy.md) > 1) continue;
        g_copies.give(copy.first, copy.count);
        copy.count = 0u;
    }
}

bool start_controller(Controller &hc, uint64_t phys) {
    hc.phys = phys;
    hc.intid = intid_of(phys);
    if (hc.intid == 0u || !hc.mmio.map(phys, 0x10000u)) {
        klog("[MALUM-AUSB] 0x%llx is not one of the RK3588's USB 3 controllers\n", phys);
        return false;
    }
    const auto caps = xhci::host::probe(hc.mmio);
    if (!caps.valid() || caps.runtime > kMaxRuntimeOffset) {
        klog("[MALUM-AUSB] xHCI @ 0x%llx not usable (version 0x%x)\n", phys, caps.version);
        return false;
    }
    xhci::host::Controller<MmioRegion, void (*)(unsigned int)> handoff{hc.mmio, caps, kpi_IODelay};
    const bool ok = handoff.prepareHandoff();
    klog("[MALUM-AUSB] xHCI @ 0x%llx DWC3 0x%x xHCI 0x%x, HCCPARAMS1 0x%x -> INTID %u%s\n", phys,
         caps.synopsys, caps.version, hc.mmio.rd32(0x10u), hc.intid,
         ok ? "" : ": it did not come back from a reset");
    return ok;
}

} // namespace

namespace port {

bool bring_up(Mode) {
    if (!prepare_memory()) return false;
    bool any = false;
    const uint64_t phys[kFunctions] = {arg("malum_xhci_bar"), arg("malum_xhci_bar2")};
    for (uint32_t c = 0u; c < kFunctions; ++c)
        if (phys[c] != 0u) any = (g_hc[c].online = start_controller(g_hc[c], phys[c])) || any;
    return any;
}
bool online(uint32_t c) noexcept {
    return g_hc[c].online;
}
uint32_t intid(uint32_t c) noexcept {
    return g_hc[c].intid;
}
bool edge(uint32_t) noexcept {
    return false;
}
void started(uint32_t c, void *) noexcept {
    __atomic_store_n(&g_hc[c].started, true, __ATOMIC_RELEASE);
}
uintptr_t cached_address(uint64_t pa) noexcept {
    if (pa >= kDramStart && pa < kDramEnd) return kpi_ml_static_ptovirt(pa);
    const uint64_t at = pa - g_area - kRingBytes;
    return g_area != 0u && at < kCopyBytes ? g_copies_va + at : 0u;
}

} // namespace port

uint64_t lost_interrupts(unsigned) noexcept {
    return ~0ULL;
}

bool runs(uint64_t phys) noexcept {
    for (Controller &hc : g_hc) {
        if (!__atomic_load_n(&hc.started, __ATOMIC_ACQUIRE) || hc.phys != phys) continue;
        return (hc.mmio.rd32(hc.mmio.rd32(0u) & 0xffu) & 1u) != 0u; /* USBCMD.RS */
    }
    return false;
}

} // namespace malum::apple_usb

using namespace malum;
using namespace malum::apple_usb;

#define MALUM_HOOK __attribute__((section(".text.malum_hooks"), used))

/* It only marks the USB drivers' commands: malum_apple_usb_setspec_hook looks for this address. */
extern "C" MALUM_HOOK bool malum_apple_usb_output_host64(void *target, uint64_t address, uint64_t length,
                                                         void *segments, uint32_t index) {
    return kpi_IODMACommand_OutputHost64(target, address, length, segments, index);
}

/* May a transfer use this piece of memory as it is? For AppleUSBHostControllerDMACommand::setMemoryDescriptor */
static bool usable_segment(void *, uint64_t address, uint64_t length, uint32_t, bool) {
    return address + length <= kDramStart;
}

/* AppleUSBXHCIRequestPool::allocateDMACommand() */
extern "C" MALUM_HOOK void *malum_apple_usb_command(void *pool) {
    const auto *fields = static_cast<const uint8_t *>(pool);
    if ((fields[56] & 1u) != 0u) return nullptr; /* requests without data */
    void *controller = *reinterpret_cast<void *const *>(fields + 96);
    return kpi_AppleUSBHostControllerDMACommand_withService(
        reinterpret_cast<void *>(malum_apple_usb_output_host64), reinterpret_cast<void *>(usable_segment),
        controller, 0u, nullptr);
}

/* AppleUSBHostControllerDMACommand::synchronize(direction) copies between a transfer's data and its copy. Before it reads the
 * copy the CPU's old lines have to go, and after it wrote one the controller must be able to see it. */
extern "C" MALUM_HOOK IOReturn malum_apple_usb_synchronize(void *command, uint32_t direction) {
    void *copy = *reinterpret_cast<void *const *>(static_cast<const uint8_t *>(command) + 144);
    const auto va = copy ? reinterpret_cast<uintptr_t>(bytes_of(copy)) : 0u;
    const uint64_t length =
        copy ? kpi_IOMemoryDescriptor_getLength(static_cast<const IOMemoryDescriptor *>(copy)) : 0u;
    if (va != 0u && (direction & 3u) == kIODirectionIn) dcache_maintain(va, length, true);
    const IOReturn result = malum_apple_usb_synchronize_body(command, direction);
    if (va != 0u && (direction & 3u) == kIODirectionOut) dcache_maintain(va, length, false);
    return result;
}

/* AppleUSBHostControllerDMACommand::createCopyBuffer(direction, length) */
extern "C" MALUM_HOOK void *malum_apple_usb_copy_buffer(void *, uint32_t direction, uint64_t length) {
    if (length == 0u || length > kCopyBytes) return nullptr;
    const platform::ScopedIoLock lock(g_lock);
    reclaim();
    Copy *copy = nullptr;
    for (Copy &c : g_copy)
        if (c.count == 0u && (!copy || (!copy->md && c.md))) copy = &c;
    if (copy && !copy->md) copy->md = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, 16u, 16u);
    const auto count = static_cast<uint32_t>((length + kPage - 1u) / kPage);
    const uint32_t first = copy && copy->md ? g_copies.take(count, 1u) : g_copies.kNone;
    if (first == g_copies.kNone) {
        if (g_refused++ % 256u == 0u) klog("[MALUM-AUSB] no memory for a transfer of %llu bytes\n", length);
        return nullptr;
    }
    if (!retarget(copy->md, g_copy_vptr, g_area + kRingBytes + uint64_t{first} * kPage, length, direction)) {
        g_copies.give(first, count);
        return nullptr;
    }
    copy->first = first;
    copy->count = count;
    kpi_OSObject_retain(reinterpret_cast<const OSObject *>(copy->md));
    return copy->md;
}

/* AppleUSBHostDMABufferMemoryDescriptor::inTaskWithOptions, for the xHCI drivers */
extern "C" MALUM_HOOK void *malum_apple_usb_dma_buffer(void *task, uint32_t options, size_t capacity,
                                                       size_t alignment, uint32_t, void *mapper) {
    void *md = kpi_AppleUSBHostDMABufferMemoryDescriptor_inTaskWithOptions(task, options, capacity, alignment,
                                                                           64u, mapper);
    if (!md || task != kpi_kernel_task || g_rings_va == 0u) return md;
    const auto count = static_cast<uint32_t>((capacity + kRingUnit - 1u) / kRingUnit);
    const auto align = static_cast<uint32_t>(alignment > kRingUnit ? alignment / kRingUnit : 1u);
    uint32_t first;
    {
        const platform::ScopedIoLock lock(g_lock);
        first = g_rings.take(count, align);
    }
    const uint64_t at = uint64_t{first} * kRingUnit;
    if (first == g_rings.kNone || !retarget(md, g_ring_vptr, g_area + at, capacity, kIODirectionInOut)) {
        klog("[MALUM-AUSB] no memory for a ring of %llu bytes\n", static_cast<uint64_t>(capacity));
        if (first != g_rings.kNone) {
            const platform::ScopedIoLock lock(g_lock);
            g_rings.give(first, count);
        }
        kpi_OSObject_release(static_cast<OSObject *>(md));
        return nullptr;
    }
    mem_zero(reinterpret_cast<void *>(g_rings_va + at), uint64_t{count} * kRingUnit);
    __asm__ volatile("dsb sy" ::: "memory");
    return md;
}

/* The original synchronize() behind its bti c, where the build put the branch to malum_apple_usb_synchronize */
__asm__(".pushsection .text.malum_hooks,\"ax\"\n"
        ".p2align 2\n"
        ".globl malum_apple_usb_synchronize_body\n"
        "malum_apple_usb_synchronize_body:\n"
        "  b kpi_AppleUSBHostControllerDMACommand_synchronize + 4\n"
        ".popsection\n");
