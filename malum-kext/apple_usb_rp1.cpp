/* Apple's USB stack on the Pi 5: the two RP1 xHCI controllers behind PCIe. docs/APPLE-USB-STACK.md
 *
 * build_malum_kext.py --apple-usb redirects these kernelcache sites here:
 *   - USB kexts' GOT imports of OutputHost64, getPhysicalAddress and the DMA buffer allocator
 *   - AppleUSBHostDMABufferMemoryDescriptor::getPhysicalSegment -> malum_apple_usb_dmabuf_segment_hook
 *   - AppleUSBXHCI::interruptOccurred               -> malum_apple_usb_interrupt_hook
 *
 * Interrupts (phase 2), the bounded controller handoff, fail-closed start and DMA-buffer handling follow
 * Pectin PR #19 (github.com/Cosmo/pectin, 0fdb947) by Cosmo, which adapted this file for Pectin; MIT.
 * Level-triggered MSI-X with the IACK after the event rings (malum_usb_level) is from Pectin 4133f41. */

#include "apple_usb.hpp"
#include "apple_usb_bridge.hpp"
#include "apple_usb_cache.hpp"
#include "apple_usb_port.hpp"
#include "boot_device.hpp"
#include "malum_platform.hpp"
#include "rp1_endpoint.hpp"
#include "rp1_msi.hpp"
#include "vma2_kpi.hpp"
#include "xhci_handoff.hpp"

extern "C" {
bool kpi_IODMACommand_OutputHost64(void *target, uint64_t address, uint64_t length, void *segments,
                                   uint32_t index);
uint64_t kpi_IOMemoryDescriptor_getPhysicalAddress(void *md);
void *kpi_AppleUSBHostDMABufferMemoryDescriptor_inTaskWithOptions(void *task, uint32_t options,
                                                                  size_t capacity, size_t alignment,
                                                                  uint32_t address_bits, void *mapper);
malum::IOReturn kpi_IOSetProcessorCacheMode(malum::task_t task, uintptr_t address, uint64_t length,
                                            uint32_t cache_mode);
extern malum::task_t kpi_kernel_task;
uintptr_t kpi_ml_static_ptovirt(uint64_t paddr);
uint64_t kpi_AppleUSBHostDMABufferMemoryDescriptor_getPhysicalSegment(void *md, uint64_t offset,
                                                                      uint64_t *length, uint32_t options);
}

namespace malum::apple_usb {
namespace {

struct ControllerInfo {
    uint64_t phys;
    unsigned line; /* RP1 IRQ of event ring 0; MIP0 vector `line` -> GIC INTID 160 + line */
    constexpr uint32_t intid() const noexcept { return rp1::msi::intid(line); }
};
constexpr ControllerInfo kControllers[kFunctions] = {
    {0x1c00200000ULL, rp1::msi::usb0}, /* INTID 191 */
    {0x1c00300000ULL, rp1::msi::usb1}, /* INTID 196 */
};
constexpr uint64_t kRp1ControllerOffset = 0x200000u;

constexpr uint64_t kGicdPhys = 0x107fff9000ULL;
constexpr uint32_t kGicdIspendr = 0x200u;
constexpr uint32_t kUsbCmdInte = 1u << 2;
constexpr uint32_t kHccParams1Ac64 = 1u;
constexpr uint32_t kMaxRuntimeOffset = 0xffdcu; /* interrupter 0 must fit the 64 KiB mapping */

/* With MSI-X, a pending interrupter seen on this many consecutive watchdog samples is kicked by hand. */
constexpr uint32_t kMsiWatchdogMs = 50u;

constexpr uint32_t kIOWriteCombineCache = 4u;
constexpr uint64_t kMaxDramPhys = 0x400000000ULL; /* 16 GiB: above every Pi 5's RAM */

struct Controller {
    MmioRegion mmio;
    uint32_t op_off;
    uint32_t rt_off;
    uint32_t pends;
    uint32_t interrupters;
    void *owner; /* the AppleUSBXHCIPCI started on it */
    bool online;
    bool msi;
    bool level; /* RP1 waits for its IACK between messages */
};
constinit Controller g_hc[kFunctions]{};
MmioRegion g_gicd;

/* Boot-arg malum_usb_level=0 goes back to edge messages. */
bool level_messages() noexcept {
    uint32_t v = 1u;
    return !kpi_PE_parse_boot_argn("malum_usb_level", &v, sizeof(v)) || v != 0u;
}

uint64_t rd64(const MmioRegion &m, uint32_t off) {
    return static_cast<uint64_t>(m.rd32(off)) | (static_cast<uint64_t>(m.rd32(off + 4u)) << 32);
}

/* Apple's driver does not log xHCI completion codes or controller state, so log the state once a device
 * has had time to enumerate. */
void dump_state(uint32_t c, uint32_t ms) {
    const Controller &hc = g_hc[c];
    const MmioRegion &m = hc.mmio;
    const uint32_t ir0 = hc.rt_off + 0x20u;
    klog("[MALUM-AUSB] t=%ums xHCI%u cmd %#x sts %#x dcbaap %#llx iman %#x erdp %#llx portsc %#x %#x %#x "
         "%s %u\n",
         ms, c, m.rd32(hc.op_off), m.rd32(hc.op_off + 4u),
         static_cast<unsigned long long>(rd64(m, hc.op_off + 0x30u)), m.rd32(ir0),
         static_cast<unsigned long long>(rd64(m, ir0 + 0x18u)), m.rd32(hc.op_off + 0x400u),
         m.rd32(hc.op_off + 0x410u), m.rd32(hc.op_off + 0x420u), hc.msi ? "msi-rescues" : "pends", hc.pends);
}

/* AppleUSBXHCI acknowledges IMAN.IP and leaves USBSTS.EINT set, so key on the interrupter. */
bool interrupter_pending(const Controller &hc) noexcept {
    const uint32_t cmd = hc.mmio.rd32(hc.op_off);
    const uint32_t iman = hc.mmio.rd32(hc.rt_off + 0x20u);
    return (cmd & kUsbCmdInte) != 0u && (iman & 3u) == 3u && iman != 0xFFFFFFFFu;
}

void set_pending(uint32_t c) noexcept {
    const uint32_t id = kControllers[c].intid();
    g_gicd.wr32(kGicdIspendr + (id / 32u) * 4u, 1u << (id % 32u));
}

/* Polled controllers (phase 1, malum_usb=apple-poll, or MSI-X unavailable): turn the pending-event state
 * into a GIC SPI by hand every 1 ms; Apple's handler then runs in normal interrupt context.
 * MSI-X controllers: a safety net only. An interrupter still pending after two samples kMsiWatchdogMs
 * apart lost its message; kick it once and count it, so a broken route degrades to slow USB with a log
 * line instead of dead USB. */
void watchdog(void *) {
    static constexpr uint32_t kDumpAt[] = {3000u, 20000u};
    bool polled = false;
    for (uint32_t c = 0; c < kFunctions; ++c)
        polled = polled || (g_hc[c].online && !g_hc[c].msi);
    const uint32_t step = polled ? 1u : kMsiWatchdogMs;
    bool stale[kFunctions] = {};
    uint32_t ms = 0, next = 0;
    for (;;) {
        for (uint32_t c = 0; c < kFunctions; ++c) {
            Controller &hc = g_hc[c];
            if (!hc.online) continue;
            const bool pending = interrupter_pending(hc);
            if (!hc.msi) {
                if (pending) {
                    set_pending(c);
                    ++hc.pends;
                }
                continue;
            }
            if ((ms % kMsiWatchdogMs) != 0u) continue;
            if (pending && stale[c]) {
                set_pending(c);
                if (hc.pends++ == 0u)
                    klog("[MALUM-AUSB] xHCI%u: MSI-X did not deliver a pending event; kicking INTID %u\n", c,
                         kControllers[c].intid());
            }
            stale[c] = pending;
        }
        if (next < sizeof(kDumpAt) / sizeof(kDumpAt[0]) && ms >= kDumpAt[next]) {
            for (uint32_t c = 0; c < kFunctions; ++c)
                if (g_hc[c].online) dump_state(c, ms);
            ++next;
        }
        kpi_IOSleep(step);
        ms += step;
    }
}

bool take_over(Mode mode) {
    const rp1::Endpoint ep = rp1::acquire();
    if (!ep.base) {
        klog("[MALUM-AUSB] PCIe2 link to RP1 is down; controllers cannot DMA\n");
        return false;
    }
    if (ep.base + kRp1ControllerOffset != kControllers[0].phys) {
        klog("[MALUM-AUSB] RP1 window at %#llx, not where the bridge maps the controllers\n",
             static_cast<unsigned long long>(ep.base));
        return false;
    }

    unsigned msi_mask = 0;
    if (mode == Mode::msi) {
        msi_mask = bootdev::usb_interrupts();
        if (!msi_mask) {
            klog("[MALUM-AUSB] firmware FDT does not show the RP1 USB MSI-X wiring; polling\n");
        } else if (!rp1::msi::prepare(ep.base)) {
            klog("[MALUM-AUSB] RP1 MSI-X setup refused; polling\n");
            msi_mask = 0;
        }
    }

    const bool level = level_messages();
    bool any = false;
    for (uint32_t c = 0; c < kFunctions; ++c) {
        Controller &hc = g_hc[c];
        if (!hc.mmio.map(kControllers[c].phys, 0x10000u)) continue;
        const uint32_t cap0 = hc.mmio.rd32(0x00u);
        const auto caps = xhci::host::probe(hc.mmio);
        if (!caps.valid() || caps.runtime > kMaxRuntimeOffset || !(hc.mmio.rd32(0x10u) & kHccParams1Ac64)) {
            klog("[MALUM-AUSB] xHCI%u @ %#llx not usable (cap0 %#010x); left to nobody\n", c,
                 static_cast<unsigned long long>(kControllers[c].phys), cap0);
            continue;
        }
        hc.op_off = caps.operational;
        hc.rt_off = caps.runtime;
        const uint32_t sts0 = hc.mmio.rd32(hc.op_off + 0x04u);
        xhci::host::Controller<MmioRegion, void (*)(unsigned int)> handoff{hc.mmio, caps, kpi_IODelay};
        if (!handoff.prepareHandoff()) {
            klog("[MALUM-AUSB] xHCI%u: firmware handoff failed (USBCMD %#x USBSTS %#x); "
                 "Apple's driver will not start on it\n",
                 c, hc.mmio.rd32(hc.op_off), hc.mmio.rd32(hc.op_off + 0x04u));
            continue;
        }
        hc.msi =
            (msi_mask & (1u << c)) != 0u && caps.interrupters && caps.interrupters <= rp1::msi::usbLines &&
            rp1::msi::route(kControllers[c].line, kControllers[c].line,
                            level ? rp1::msi::Trigger::level : rp1::msi::Trigger::edge, caps.interrupters);
        hc.level = hc.msi && level;
        hc.interrupters = caps.interrupters;
        hc.online = true;
        any = true;
        klog("[MALUM-AUSB] xHCI%u @ %#llx DWC3 %#010x xHCI %#06x, %u interrupters -> INTID %u (%s); "
             "USBSTS %#x -> %#x after reset\n",
             c, static_cast<unsigned long long>(kControllers[c].phys), caps.synopsys, caps.version,
             caps.interrupters, kControllers[c].intid(),
             hc.level ? "MSI-X level"
             : hc.msi ? "MSI-X edge"
                      : "polled",
             sts0, hc.mmio.rd32(hc.op_off + 0x04u));
    }
    if (!any) return false;

    if (!g_gicd.map(kGicdPhys, 0x1000u)) {
        klog("[MALUM-AUSB] cannot map GICD; no polled interrupts or MSI-X safety net\n");
    } else {
        kpi_IOCreateThread(watchdog, nullptr);
    }
    return true;
}

/* Rings, contexts, DCBAA and scratchpads come from this allocator and are touched by the CPU and the
 * controller with no cache maintenance in between, which only works on a coherent bus. BCM2712 PCIe is
 * not coherent, so remap them write-combine (Normal non-cacheable). The allocator hands out whole,
 * page-aligned kernel_map pages (it always passes a physical mask). Returns false if the buffer could not
 * be made safe; the caller then refuses it rather than let the controller corrupt it later. */
bool make_uncached(void *md, size_t capacity) {
    void *va = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(static_cast<IOBufferMemoryDescriptor *>(md));
    const uintptr_t addr = reinterpret_cast<uintptr_t>(va);
    constexpr size_t mask = kHostPageSize - 1u;
    if (!va || (addr & mask) != 0u || capacity == 0u || capacity > SIZE_MAX - mask) {
        klog("[MALUM-AUSB] DMA buffer %p (%#llx B) not page-granular\n", va,
             static_cast<unsigned long long>(capacity));
        return false;
    }
    const uint64_t len = (capacity + mask) & ~mask;
    /* The allocator zero-filled this buffer through a cacheable mapping. Those dirty lines must reach RAM
     * now: left in L2/L3 they are evicted later, on top of whatever the driver and the controller wrote
     * since through the write-combine mapping (seen: DCBAA, contexts, scratchpad and TD pool turning to
     * zeros under a running controller). IOFlushProcessorCache and flush_dcache are no-ops on this
     * coherent-platform kernel, so clean+invalidate by VA here; the caches are physically tagged, so
     * that covers the physical-aperture alias too. Again after the remap, for lines fetched meanwhile. */
    dcache_clean_invalidate(addr, len);
    const IOReturn ret = kpi_IOSetProcessorCacheMode(kpi_kernel_task, addr, len, kIOWriteCombineCache);
    dcache_clean_invalidate(addr, len);
    if (ret != kIOReturnSuccess) {
        klog("[MALUM-AUSB] DMA buffer %p pa %#llx +%#llx -> write-combine: %#x\n", va,
             static_cast<unsigned long long>(kpi_IOMemoryDescriptor_getPhysicalAddress(md)),
             static_cast<unsigned long long>(len), static_cast<uint32_t>(ret));
        return false;
    }
    return true;
}

} // namespace

namespace port {

bool bring_up(Mode mode) {
    return take_over(mode);
}
bool online(uint32_t c) noexcept {
    return g_hc[c].online;
}
uint32_t intid(uint32_t c) noexcept {
    return kControllers[c].intid();
}
bool edge(uint32_t c) noexcept {
    return g_hc[c].msi;
}
void started(uint32_t c, void *driver) noexcept {
    __atomic_store_n(&g_hc[c].owner, driver, __ATOMIC_RELEASE);
}
uintptr_t cached_address(uint64_t pa) noexcept {
    return pa < kMaxDramPhys ? kpi_ml_static_ptovirt(pa) : 0u;
}

} // namespace port

uint64_t lost_interrupts(unsigned c) noexcept {
    return c < kFunctions && g_hc[c].online && g_hc[c].msi ? g_hc[c].pends : ~0ULL;
}

} // namespace malum::apple_usb

using namespace malum;
using namespace malum::apple_usb;

#define MALUM_HOOK __attribute__((section(".text.malum_hooks"), used))

/* After AppleUSBXHCI::interruptOccurred has drained the event rings: let RP1 send the next message. It sends one
 * at once if a line is still high, so an event that arrived meanwhile cannot be missed. The read makes Apple's
 * posted register writes reach the controller first. */
extern "C" MALUM_HOOK void malum_apple_usb_ack_irq(void *self) {
    for (uint32_t c = 0; c < kFunctions; ++c) {
        const Controller &hc = g_hc[c];
        if (!hc.level || __atomic_load_n(&hc.owner, __ATOMIC_ACQUIRE) != self) continue;
        (void)hc.mmio.rd32(hc.op_off + 4u);
        for (uint32_t i = 0; i < hc.interrupters; ++i)
            rp1::msi::acknowledge(kControllers[c].line + i);
    }
}

/* RP1 masters reach host RAM only through the RC_BAR4 window at bus 0x10_0000_0000.
 * This runs for every segment prepare() generates. IODMACommand's own synchronize goes through cache
 * routines that are no-ops on this coherent-platform kernel, so clean+invalidate the segment here, through
 * the physical aperture, before the controller sees it. */
extern "C" MALUM_HOOK bool malum_apple_usb_output_host64(void *target, uint64_t address, uint64_t length,
                                                         void *segments, uint32_t index) {
    dcache_maintain_phys(address & ~platform::kRp1DmaWindowBase, length, true);
    return kpi_IODMACommand_OutputHost64(target, address | platform::kRp1DmaWindowBase, length, segments,
                                         index);
}

extern "C" MALUM_HOOK uint64_t malum_apple_usb_get_physical_address(void *md) {
    const uint64_t pa = kpi_IOMemoryDescriptor_getPhysicalAddress(md);
    return pa != 0u ? (pa | platform::kRp1DmaWindowBase) : 0u;
}

extern "C" MALUM_HOOK void *malum_apple_usb_dma_buffer(void *task, uint32_t options, size_t capacity,
                                                       size_t alignment, uint32_t address_bits,
                                                       void *mapper) {
    void *md = kpi_AppleUSBHostDMABufferMemoryDescriptor_inTaskWithOptions(task, options, capacity, alignment,
                                                                           address_bits, mapper);
    if (md && task == kpi_kernel_task && !make_uncached(md, capacity)) {
        klog("[MALUM-AUSB] cannot share DMA buffer with RP1; refusing it\n");
        kpi_OSObject_release(static_cast<OSObject *>(md));
        return nullptr;
    }
    return md;
}

__asm__(
    ".pushsection .text.malum_hooks,\"ax\"\n"
    ".p2align 2\n"
    /* AppleUSBXHCI::interruptOccurred(source, count): Apple's body, then the RP1 acknowledge. */
    ".globl malum_apple_usb_interrupt_hook\n"
    "malum_apple_usb_interrupt_hook:\n"
    "  stp  x29, x30, [sp, #-32]!\n"
    "  mov  x29, sp\n"
    "  str  x0, [sp, #16]\n"
    "  bl   kpi_AppleUSBXHCI_interruptOccurred + 4\n"
    "  ldr  x0, [sp, #16]\n"
    "  bl   malum_apple_usb_ack_irq\n"
    "  ldp  x29, x30, [sp], #32\n"
    "  ret\n"
    "\n"
    /* AppleUSBHostDMABufferMemoryDescriptor::getPhysicalSegment(offset, *len, options). Without a mapper it
         * returns the CPU physical address; plain lookups (options without kIOMemoryMapperNone 0x800 or
         * _kIOMemorySourceSegment 0x2000) feed TRB pointers, so move RAM addresses into the RP1 DMA window.
         * performOperation's cache maintenance passes those bits and must keep the real address. */
    ".globl malum_apple_usb_dmabuf_segment_hook\n"
    "malum_apple_usb_dmabuf_segment_hook:\n"
    "  stp  x29, x30, [sp, #-32]!\n"
    "  mov  x29, sp\n"
    "  str  w3, [sp, #16]\n"
    "  bl   kpi_AppleUSBHostDMABufferMemoryDescriptor_getPhysicalSegment + 4\n"
    "  ldr  w3, [sp, #16]\n"
    "  tbnz w3, #11, 1f\n"
    "  tbnz w3, #13, 1f\n"
    "  cbz  x0, 1f\n"
    "  lsr  x9, x0, #36\n"
    "  cbnz x9, 1f\n"
    "  orr  x0, x0, #0x1000000000\n"
    "1:\n"
    "  ldp  x29, x30, [sp], #32\n"
    "  ret\n"
    ".popsection\n");
