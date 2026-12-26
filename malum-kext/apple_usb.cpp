/* Apple's own USB stack on xHCI controllers that have no PCI: the kext side of docs/APPLE-USB-STACK.md. What depends on the
 * board is in apple_usb_rp1.cpp and apple_usb_rk3588.cpp (apple_usb_port.hpp).
 *
 * build_malum_kext.py --apple-usb redirects these kernelcache sites here:
 *   - AppleVirtualPlatformPCIE config accessors   -> malum_apple_usb_cfg_*      (emulated config space)
 *   - ...InterruptResolver::resolvePCIInterrupt     -> malum_apple_usb_resolve_irq
 *   - AppleUSBXHCIPCI::start                        -> malum_apple_usb_xhcipci_start_hook
 *   - IODMACommand setSpecification/prepare/complete -> malum_apple_usb_{setspec,prepare,complete}_hook
 *   - IOMemoryDescriptor::performOperation          -> malum_apple_usb_perfop_hook (real incoherent-IO ops)
 *   - USB kexts' GOT imports of OutputHost64, getPhysicalAddress and the DMA buffer allocator
 * apple_usb_dt.py adds the /arm-io/pcie node that makes AppleVirtualPlatformPCIE match at all; without
 * it none of this code runs.
 *
 * Interrupts (phase 2), the bounded controller handoff, fail-closed start and DMA-buffer handling follow
 * Pectin PR #19 (github.com/Cosmo/pectin, 0fdb947) by Cosmo, which adapted this file for Pectin; MIT.
 * Level-triggered MSI-X with the IACK after the event rings (malum_usb_level) is from Pectin 4133f41. */

#include "apple_usb.hpp"

#include "apple_usb_bridge.hpp"
#include "apple_usb_cache.hpp"
#include "apple_usb_port.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

extern "C" {
malum::IOReturn kpi_AppleVirtualPlatformPCIEInterruptResolver_setDeviceInterrupts(void *resolver, void *nub,
                                                                                  uint32_t *vectors,
                                                                                  uint32_t count);
}

namespace malum::apple_usb {
namespace {

constexpr uint32_t kIOMemoryIncoherentIOFlush = 1u;
constexpr uint32_t kIOMemoryMapperNone = 0x800u;

/* MSI_TYPER: bit 31 is required by AppleVirtualPlatformPCIEMSIController::init. The vectors are never
 * allocated because the functions have no MSI capability. */
constexpr uint32_t kMsiTyper = 0x80000000u | (1000u << 16) | 8u;

constinit Bridge g_bridge;

/* The bridge may be probed before start_drivers(), so the boot-arg tells which network controllers there are. */
Bridge &bridge() noexcept {
#ifdef MALUM_NVME_ONLY
    static uint32_t known;
    if (__atomic_load_n(&known, __ATOMIC_ACQUIRE) == 0u) {
        static constexpr const char *kNames[] = {"malum_eth_bar", "malum_eth_bar2"};
        for (const char *name : kNames) {
            uint64_t bar = 0u;
            if (!kpi_PE_parse_boot_argn(name, &bar, sizeof(bar)) || bar == 0u) break;
            ++g_bridge.networks;
        }
        __atomic_store_n(&known, 1u, __ATOMIC_RELEASE);
    }
#endif
    return g_bridge;
}

enum InitState : uint32_t { kIdle, kStarting, kReady, kFailed };
uint32_t g_init_state;

Mode parse_mode() noexcept {
    char value[16] = {};
    if (!kpi_PE_parse_boot_argn("malum_usb", value, sizeof(value) - 1)) return Mode::off;
    const auto is = [&value](const char *want) {
        size_t i = 0;
        for (; want[i]; ++i)
            if (value[i] != want[i]) return false;
        return value[i] == '\0';
    };
    if (is("apple")) return Mode::msi;
    if (is("apple-poll")) return Mode::poll;
    return Mode::off;
}

/* AppleUSBXHCIPCI::start only walks the nub's existing IOInterruptSpecifiers; nothing on this platform
 * fills them for a legacy INTx device (IOPCIBridge's ResolvePCIInterrupt platform call never reaches the
 * vma2 resolver here). Publish them the way the resolver would. setDeviceInterrupts ignores `this`
 * (apple_usb_patches.check_pcidevice_layout pins that). The resolver publishes a level-triggered
 * specifier, which is right for the polled path; an MSI-X controller keeps the resolver's GIC reference
 * but gets an edge specifier {intid, 0}, since MIP0 signals one edge per message (Pectin PR #19). */
bool publish_interrupt(void *nub, uint32_t device, uint32_t c) {
    uint32_t vector = port::intid(c);
    const IOReturn r =
        kpi_AppleVirtualPlatformPCIEInterruptResolver_setDeviceInterrupts(nullptr, nub, &vector, 1u);
    bool ok = r == kIOReturnSuccess;
    if (ok && port::edge(c)) {
        const uint32_t specifier[] = {vector, 0u};
        auto *data = reinterpret_cast<OSObject *>(kpi_OSData_withBytes(specifier, sizeof(specifier)));
        OSObject *array = data ? kpi_OSArray_withCapacity(1u) : nullptr;
        ok = array && kpi_OSArray_setObject(array, data) &&
             kpi_IORegistryEntry_setPropObj(nub, "IOInterruptSpecifiers", array);
        if (array) kpi_OSObject_release(array);
        if (data) kpi_OSObject_release(data);
    }
    klog("[MALUM-AUSB] 00:%02x.0 INTA -> xHCI%u INTID %u (%s): %#x%s\n", device, c, vector,
         port::edge(c) ? "edge" : "level", static_cast<uint32_t>(r), ok ? "" : " FAILED");
    return ok;
}

} // namespace

bool selected() noexcept {
    return parse_mode() != Mode::off;
}

} // namespace malum::apple_usb

using namespace malum;
using namespace malum::apple_usb;

/* Referenced only by address: the DT points the GIC's reg[2] and the bridge's ECAM reg at this page. */
extern "C" __attribute__((section(".rodata.malum_msi_frame"), aligned(4096), used))
const uint32_t malum_apple_usb_msi_frame[1024] = {0u, 0u, kMsiTyper};

#define MALUM_HOOK __attribute__((section(".text.malum_hooks"), used))

/* AppleVirtualPlatformPCIE::configWrite* logs the configurator's command and BAR changes. */
static void cfg_write(uint32_t space, uint32_t offset, uint32_t width, uint32_t value) {
    const auto a = Bridge::decode(space, offset);
    const uint32_t cmd0 = g_bridge.read(space, 0x04u, 2u), bar0 = g_bridge.read(space, 0x10u, 4u);
    bridge().write(space, offset, width, value);
    const uint32_t cmd = g_bridge.read(space, 0x04u, 2u), bar = g_bridge.read(space, 0x10u, 4u);
    if (a.bus == 0u && a.fn == 0u && a.dev < kFunctions &&
        (cmd != cmd0 || (bar != bar0 && bar != 0xFFF00000u)))
        klog("[MALUM-AUSB] 00:%02x.0 cmd %#06x bar0 %#010x\n", a.dev, cmd, bar);
}

/* AppleVirtualPlatformPCIE::configRead{32,16,8} and configWrite{32,16,8}
 * (this, IOPCIAddressSpace, UInt8 offset[, value]). Narrow results are returned zero-extended to 32 bits. */
extern "C" MALUM_HOOK uint32_t malum_apple_usb_cfg_read32(void *, uint32_t space, uint32_t offset) {
    return bridge().read(space, offset & 0xFCu, 4u);
}
extern "C" MALUM_HOOK uint32_t malum_apple_usb_cfg_read16(void *, uint32_t space, uint32_t offset) {
    return bridge().read(space, offset & 0xFEu, 2u);
}
extern "C" MALUM_HOOK uint32_t malum_apple_usb_cfg_read8(void *, uint32_t space, uint32_t offset) {
    return bridge().read(space, offset & 0xFFu, 1u);
}
extern "C" MALUM_HOOK void malum_apple_usb_cfg_write32(void *, uint32_t space, uint32_t offset, uint32_t v) {
    cfg_write(space, offset & 0xFCu, 4u, v);
}
extern "C" MALUM_HOOK void malum_apple_usb_cfg_write16(void *, uint32_t space, uint32_t offset, uint32_t v) {
    cfg_write(space, offset & 0xFEu, 2u, v & 0xFFFFu);
}
extern "C" MALUM_HOOK void malum_apple_usb_cfg_write8(void *, uint32_t space, uint32_t offset, uint32_t v) {
    cfg_write(space, offset & 0xFFu, 1u, v & 0xFFu);
}

/* IOPCIBridge::resolveLegacyInterrupts calls resolvePCIInterrupt(provider, deviceNum, pin, &irq). */
extern "C" MALUM_HOOK IOReturn malum_apple_usb_resolve_irq(void *, void *, uint32_t device, uint32_t pin,
                                                           uint32_t *irq) {
    if (!irq) return kIOReturnBadArgument;
    const int c = pin == 0u ? g_bridge.controller(device) : -1;
    if (c < 0) return kIOReturnUnsupported;
    *irq = port::intid(static_cast<uint32_t>(c));
    klog("[MALUM-AUSB] 00:%02x.0 INTA -> xHCI%d INTID %u\n", device, c, *irq);
    return kIOReturnSuccess;
}

/* Runs at the top of every AppleUSBXHCIPCI::start, before Apple resets the controller. The first caller
 * does the one-time setup while any concurrent caller waits. Returning false makes start fail, so Apple's
 * driver never touches a controller that did not come back from the firmware handoff (Pectin PR #19). */
extern "C" MALUM_HOOK bool malum_apple_usb_prestart(void *self, void *provider) {
    if (!provider) return false;
    /* IOPCIDevice::space; apple_usb_patches.check_pcidevice_layout pins the +168 offset. */
    const uint32_t space =
        *reinterpret_cast<const volatile uint32_t *>(static_cast<const uint8_t *>(provider) + 168);
    const auto addr = Bridge::decode(space, 0);
    const int c = g_bridge.controller(addr.dev);
    if (addr.bus || addr.fn || c < 0) {
        klog("[MALUM-AUSB] 00:%02x.%u has no controller behind its BAR\n", addr.dev, addr.fn);
        return false;
    }
    uint32_t expected = kIdle;
    if (__atomic_compare_exchange_n(&g_init_state, &expected, kStarting, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE)) {
        const Mode mode = parse_mode();
        klog("[MALUM-AUSB] Apple USB stack, %s interrupts (msi frame %p)\n",
             mode == Mode::poll ? "polled" : "MSI-X", static_cast<const void *>(malum_apple_usb_msi_frame));
        const bool ok = mode != Mode::off && port::bring_up(mode);
        __atomic_store_n(&g_init_state, ok ? kReady : kFailed, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) == kStarting)
            kpi_IOSleep(1u);
    }
    if (__atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) != kReady || !port::online(static_cast<uint32_t>(c)))
        return false;
    if (!publish_interrupt(provider, addr.dev, static_cast<uint32_t>(c))) return false;
    port::started(static_cast<uint32_t>(c), self);
    return true;
}

/* IOMemoryDescriptor::performOperation for kIOMemoryIncoherentIOFlush (1) and kIOMemoryIncoherentIOStore
 * (2), reached from malum_apple_usb_perfop_hook. This kernel implements both as a bare `dsb sy`, so
 * IODMACommand's kNonCoherent prepare (store) and complete (flush) never touched the caches, and nothing
 * invalidated an IN buffer after the device wrote it. Do what xnu does on a non-coherent platform: walk the
 * CPU-physical segments and clean (store) or clean+invalidate (flush) each one. A hole in the descriptor is
 * an error, not a silent partial flush. */
extern "C" MALUM_HOOK IOReturn malum_apple_usb_incoherent_io(void *md, uint32_t op, uint64_t offset,
                                                             uint64_t length) {
    using GetLength = uint64_t (*)(void *);
    using GetSegment = uint64_t (*)(void *, uint64_t, uint64_t *, uint32_t);
    void *const *vt = *static_cast<void *const *const *>(md);
    const uint64_t total = reinterpret_cast<GetLength>(vt[kpi::kSlotMdGetLength])(md);
    const auto get_segment = reinterpret_cast<GetSegment>(vt[kpi::kSlotMdGetPhysicalSegment]);
    if (offset >= total) return kIOReturnSuccess;
    if (length > total - offset) length = total - offset;
    const bool invalidate = op == kIOMemoryIncoherentIOFlush;
    while (length != 0u) {
        uint64_t seg = 0u;
        const uint64_t pa = get_segment(md, offset, &seg, kIOMemoryMapperNone);
        if (pa == 0u || seg == 0u) return kIOReturnIOError;
        if (seg > length) seg = length;
        dcache_maintain_phys(pa, seg, invalidate);
        offset += seg;
        length -= seg;
    }
    return kIOReturnSuccess;
}

/* Entry-point hooks. The build patches the first instruction of each target into `b <hook>` after checking
 * that it is the expected word; each hook ends by running that word (or skipping it when it is a
 * bti/pacibsp hint, a no-op on Cortex-A76) and branching to target+4.
 *
 * IODMACommand layout (checked by the build): fOutSeg at +80, fMappingOptions at +100. A command whose
 * segment function is our OutputHost64 wrapper is a USB DMA command: force kNonCoherent (2) so prepare()
 * cleans and complete() cleans+invalidates the buffer, and force those flags on in case the caller
 * passed false. */
__asm__(
    ".pushsection .text.malum_hooks,\"ax\"\n"
    ".p2align 2\n"
    ".globl malum_apple_usb_setspec_hook\n"
    "malum_apple_usb_setspec_hook:\n"
    "  adrp x16, malum_apple_usb_output_host64\n"
    "  add  x16, x16, :lo12:malum_apple_usb_output_host64\n"
    "  cmp  x1, x16\n"
    "  b.ne 1f\n"
    "  and  w3, w3, #0xfffffff0\n"
    "  orr  w3, w3, #2\n"
    "1:\n"
    "  b    kpi_IODMACommand_setSpecification + 4\n"
    "\n"
    ".globl malum_apple_usb_prepare_hook\n"
    "malum_apple_usb_prepare_hook:\n"
    "  ldr  x16, [x0, #80]\n"
    "  adrp x17, malum_apple_usb_output_host64\n"
    "  add  x17, x17, :lo12:malum_apple_usb_output_host64\n"
    "  cmp  x16, x17\n"
    "  b.ne 1f\n"
    "  mov  w3, #1\n"
    "1:\n"
    "  b    kpi_IODMACommand_prepare + 4\n"
    "\n"
    ".globl malum_apple_usb_complete_hook\n"
    "malum_apple_usb_complete_hook:\n"
    "  ldr  x16, [x0, #80]\n"
    "  adrp x17, malum_apple_usb_output_host64\n"
    "  add  x17, x17, :lo12:malum_apple_usb_output_host64\n"
    "  cmp  x16, x17\n"
    "  b.ne 1f\n"
    "  mov  w1, #1\n"
    "1:\n"
    "  ldr  w8, [x0, #104]\n"
    "  b    kpi_IODMACommand_complete + 4\n"
    "\n"
    /* IOMemoryDescriptor::performOperation(options, offset, length): ops 1 and 2 go to the C routine above,
     * everything else to the original past its pacibsp. */
    ".globl malum_apple_usb_perfop_hook\n"
    "malum_apple_usb_perfop_hook:\n"
    "  sub  w16, w1, #1\n"
    "  cmp  w16, #1\n"
    "  b.ls malum_apple_usb_incoherent_io\n"
    "  b    kpi_IOMemoryDescriptor_performOperation + 4\n"
    "\n"
    /* AppleUSBXHCIPCI::start(provider): run the prestart routine; if it refuses the controller, return
     * false from start without running Apple's body. */
    ".globl malum_apple_usb_xhcipci_start_hook\n"
    "malum_apple_usb_xhcipci_start_hook:\n"
    "  stp  x29, x30, [sp, #-32]!\n"
    "  mov  x29, sp\n"
    "  stp  x0, x1, [sp, #16]\n"
    "  bl   malum_apple_usb_prestart\n"
    "  cbz  w0, 1f\n"
    "  ldp  x0, x1, [sp, #16]\n"
    "  ldp  x29, x30, [sp], #32\n"
    "  b    kpi_AppleUSBXHCIPCI_start + 4\n"
    "1:\n"
    "  ldp  x29, x30, [sp], #32\n"
    "  ret\n"
    "\n"
    ".popsection\n");
