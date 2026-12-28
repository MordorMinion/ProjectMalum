/* The service "MalumUsb2" (usb2_uapi.h). One client at a time, of root: who has these registers can make the controllers write
 * anywhere below 4 GiB. When it goes, both kinds of controllers are stopped, so that they do not go on with its memory. */

#include "usb2_rk3588.hpp"
#include "irq_kernel.hpp"
#include "malum_platform.hpp"
#include "usb2_uapi.h"
#include "vma2_kpi.hpp"

extern "C" void *kpi_AppleUSBRequest_getTransactionList(const void *request);

#define MALUM_HOOK __attribute__((section(".text.malum_hooks"), used))

namespace malum::usb2 {

namespace {

constexpr uint32_t kServiceSize = 0x180u, kClientSize = 0x200u;
/* EHCI and OHCI of the two ports; Linux, rk3588-base.dtsi (GPL-2.0+ or MIT) */
constexpr uint64_t kRegisters[2u * USB2_PORTS] = {0xfc800000u, 0xfc840000u, 0xfc880000u, 0xfc8c0000u};

CustomMetaClass g_service_meta{}, g_client_meta{};
uint64_t *g_client_vptr = nullptr;
void (*g_client_base_dtor)(void *) = nullptr;
uint64_t g_pool = 0u;
MmioRegion g_regs[2u * USB2_PORTS]{};
DeviceInterrupt g_interrupt[USB2_PORTS]{};
bool g_lines = false; /* there are interrupts */
void *g_client = nullptr;

const OSMetaClass *service_meta(const void *) noexcept {
    return g_service_meta.as_meta();
}
const OSMetaClass *client_meta(const void *) noexcept {
    return g_client_meta.as_meta();
}
OSObject *no_alloc(const OSMetaClass *) noexcept {
    return nullptr;
}
void no_dtor(void *) noexcept {}

/* Of EHCI for even, of OHCI for odd numbers */
void silence(uint32_t controller) noexcept {
    MmioRegion &regs = g_regs[controller];
    const uint32_t at = controller % 2u == 0u ? (regs.rd32(0u) & 0xffu) + 8u : 0x14u;
    regs.wr32(at, controller % 2u == 0u ? 0u : 1u << 31);
    (void)regs.rd32(at); /* so that it has arrived before the line is looked at again */
}

/* In interrupt context */
void on_interrupt(OSObject *, void *, IOService *, int index) {
    const auto controller = static_cast<uint32_t>(index);
    if (controller >= 2u * USB2_PORTS) return;
    silence(controller);
    g_interrupt[controller / 2u].signal();
}

void take_lines() noexcept {
    for (uint32_t i = 0u; i < 2u * USB2_PORTS; ++i)
        silence(i);
    for (DeviceInterrupt &each : g_interrupt)
        if (!each.enable()) return;
    for (uint32_t i = 0u; i < 2u * USB2_PORTS; ++i)
        if (!take_interrupt("/arm-io/malum-usb2", static_cast<int>(i), on_interrupt, nullptr)) return;
    g_lines = true;
}

IOReturn wait_for_interrupt(const IOExternalMethodArguments &args) noexcept {
    if (args.scalarInputCount != 2u || args.scalarOutputCount != 1u || args.scalarInput[0] >= USB2_PORTS)
        return kIOReturnBadArgument;
    if (!g_lines) return kIOReturnUnsupported;
    DeviceInterrupt &interrupt = g_interrupt[args.scalarInput[0]];
    (void)interrupt.sleep(static_cast<uint32_t>(args.scalarInput[1]), 500000u);
    args.scalarOutput[0] = interrupt.ticket();
    return kIOReturnSuccess;
}

void stop_controllers() noexcept {
    for (uint32_t i = 0u; i < 2u * USB2_PORTS; ++i)
        silence(i);
    for (uint32_t i = 0u; i < 2u * USB2_PORTS; ++i) {
        MmioRegion &regs = g_regs[i];
        if (i % 2u == 0u) {
            const uint32_t command = regs.rd32(0u) & 0xffu;
            regs.wr32(command, regs.rd32(command) & ~1u); /* USBCMD.RunStop */
        } else {
            regs.wr32(0x14u, ~0u);     /* HcInterruptDisable */
            regs.wr32(0x04u, 3u << 6); /* HcControl: suspended */
        }
    }
    kpi_IOSleep(3u);
}

void leave(void *self) noexcept {
    void *expected = self;
    if (__atomic_load_n(&g_client, __ATOMIC_ACQUIRE) != self) return;
    stop_controllers();
    (void)__atomic_compare_exchange_n(&g_client, &expected, nullptr, false, __ATOMIC_ACQ_REL,
                                      __ATOMIC_ACQUIRE);
}

void client_dtor1(void *self) noexcept {
    leave(self);
    if (g_client_base_dtor) g_client_base_dtor(self);
}
void client_dtor0(void *self) noexcept {
    client_dtor1(self);
    kpi_IOFreeData(self, kClientSize);
}
IOReturn client_close(void *self) noexcept {
    leave(self);
    kpi_IOService_terminate(static_cast<IOService *>(self), 0u);
    return kIOReturnSuccess;
}

IOReturn client_memory(void *, uint32_t type, IOOptionBits *options, IOMemoryDescriptor **memory) noexcept {
    if (!options || !memory) return kIOReturnBadArgument;
    if (type > 2u * USB2_PORTS) return kIOReturnNotFound;
    *memory = type == 0u
                  ? kpi_IOMemoryDescriptor_withPhysicalAddress(g_pool, USB2_POOL_BYTES, kIODirectionInOut)
                  : kpi_IOMemoryDescriptor_withPhysicalAddress(kRegisters[type - 1u], USB2_REGISTER_BYTES,
                                                               kIODirectionInOut);
    *options = 0u; /* the cache mode is the caller's */
    return *memory ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn client_method(void *, uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                       OSObject *, void *) noexcept {
    if (!args) return kIOReturnBadArgument;
    if (selector == USB2_WAIT) return wait_for_interrupt(*args);
    if (selector != USB2_QUERY) return kIOReturnUnsupported;
    if (!args->structureOutput || args->structureOutputSize != sizeof(usb2_info)) return kIOReturnBadArgument;
    const usb2_info info{USB2_PORTS, static_cast<uint32_t>(g_pool), USB2_POOL_BYTES, 0u};
    mem_copy(args->structureOutput, &info, sizeof(info));
    return kIOReturnSuccess;
}

IOReturn new_client5(void *self, task_t task, void *security, uint32_t type, OSDictionary *properties,
                     IOUserClient **handler) noexcept {
    if (!handler) return kIOReturnBadArgument;
    if (kpi_kauth_getuid() != 0u) return kIOReturnNotPrivileged;
    void *memory = kpi_IOMallocData(kClientSize), *nobody = nullptr;
    if (!memory) return kIOReturnNoMemory;
    if (!__atomic_compare_exchange_n(&g_client, &nobody, memory, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        kpi_IOFreeData(memory, kClientSize);
        return kIOReturnBusy;
    }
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
    *handler = static_cast<IOUserClient *>(memory);
    return kIOReturnSuccess;
}
IOReturn new_client4(void *self, task_t task, void *security, uint32_t type,
                     IOUserClient **handler) noexcept {
    return new_client5(self, task, security, type, nullptr, handler);
}

/* IOUSBHostIsochronousTransaction of Apple's IOUSBHost.framework */
struct __attribute__((packed)) Transaction {
    int32_t status;
    uint32_t requested, offset, received;
    uint64_t time;
    uint32_t options;
};
static_assert(sizeof(Transaction) == 28u);

} // namespace

/* AppleUSBUserHCIRequest::finish() is about to copy what an IN transfer has brought from the buffer in between, `bytes`, to
 * that of the one who asked. Returns how much of it, for all but isochronous transfers. Of those update() does not count the
 * bytes, so that programs got nothing; they are copied here, only what came of each packet. The list may be in memory of the
 * program: each entry is read once. */
extern "C" MALUM_HOOK uint32_t malum_usb2_copy_back(const uint8_t *request, IOMemoryDescriptor *memory,
                                                    const uint8_t *bytes) {
    uint32_t packets, counted;
    mem_copy(&packets, request + 120u, sizeof(packets));
    mem_copy(&counted, request + 124u, sizeof(counted));
    if (packets == 0u) return counted;
    const auto *list = static_cast<const uint8_t *>(kpi_AppleUSBRequest_getTransactionList(request));
    const uint64_t length = kpi_IOMemoryDescriptor_getLength(memory);
    for (uint32_t i = 0u; list && i < packets; ++i) {
        Transaction t;
        mem_copy(&t, list + uint64_t{i} * sizeof(t), sizeof(t));
        if (t.received != 0u && uint64_t{t.offset} + t.received <= length)
            (void)kpi_IOMemoryDescriptor_writeBytes(memory, t.offset, bytes + t.offset, t.received);
    }
    return counted;
}

/* In place of `ldr w3, [x20, #124]`, between the arguments of a call: x2 and x17 have to stay, x21 is the memory */
__asm__(".pushsection .text.malum_hooks,\"ax\"\n"
        ".p2align 2\n"
        ".globl malum_usb2_copy_back_call\n"
        "malum_usb2_copy_back_call:\n"
        "  stp x29, x30, [sp, #-32]!\n"
        "  mov x29, sp\n"
        "  stp x2, x17, [sp, #16]\n"
        "  mov x0, x20\n"
        "  mov x1, x21\n"
        "  bl malum_usb2_copy_back\n"
        "  mov w3, w0\n"
        "  ldp x2, x17, [sp, #16]\n"
        "  ldp x29, x30, [sp], #32\n"
        "  ret\n"
        ".popsection\n");

bool start(uint64_t pool) noexcept {
    if (pool % 0x4000u != 0u || pool == 0u || pool + USB2_POOL_BYTES > 0xf0000000ULL) {
        klog("[MALUM-USB2] malum_usb2_dma=0x%llx is not usable\n", pool);
        return false;
    }
    g_pool = pool;
    for (uint32_t i = 0u; i < 2u * USB2_PORTS; ++i) {
        if (!g_regs[i].map(kRegisters[i], USB2_REGISTER_BYTES)) return false;
        /* EHCI: its version 1.0 in the capability registers; OHCI: HcRevision 1.0 */
        const uint32_t first = g_regs[i].rd32(0u);
        if (i % 2u == 0u ? first >> 16 != 0x0100u : (first & 0xffu) != 0x10u) {
            klog("[MALUM-USB2] no controller at 0x%llx (0x%08x)\n", kRegisters[i], first);
            return false;
        }
    }
    take_lines();
    void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool ok =
        g_client_meta.init("MalumUsb2UserClient", &kpi_gMetaClass_IOUserClient, kClientSize, no_alloc) &&
        g_service_meta.init(USB2_SERVICE, &kpi_gMetaClass_IOService, kServiceSize, no_alloc);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    g_client_vptr = clone_vtable(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient);
    uint64_t *vptr = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    void *object = kpi_IOMallocData(kServiceSize);
    if (!ok || !g_client_vptr || !vptr || !object) return false;
    g_client_base_dtor = reinterpret_cast<void (*)(void *)>(g_client_vptr[kpi::kSlotDtorD1]);
    set_vslot(g_client_vptr, kpi::kSlotDtorD1, client_dtor1);
    set_vslot(g_client_vptr, kpi::kSlotDtorD0, client_dtor0);
    set_vslot(g_client_vptr, kpi::kSlotGetMetaClass, client_meta);
    set_vslot(g_client_vptr, kpi::kSlotUCClientClose, client_close);
    set_vslot(g_client_vptr, kpi::kSlotUCClientMemoryForType, client_memory);
    set_vslot(g_client_vptr, kpi::kSlotUCExternalMethod, client_method);
    set_vslot(vptr, kpi::kSlotDtorD1, no_dtor);
    set_vslot(vptr, kpi::kSlotDtorD0, no_dtor);
    set_vslot(vptr, kpi::kSlotGetMetaClass, service_meta);
    set_vslot(vptr, kpi::kSlotNewUserClient5, new_client5);
    set_vslot(vptr, kpi::kSlotNewUserClient4, new_client4);

    mem_zero(object, kServiceSize);
    auto *service = static_cast<IOService *>(object);
    kpi_IOService_ctor(service, g_service_meta.as_meta());
    install_vptr(service, vptr);
    kpi_OSMetaClass_instanceConstructed(g_service_meta.as_meta());
    if (!kpi_IOService_init(service, nullptr)) return false;
    kpi_IORegistryEntry_setName(service, USB2_SERVICE, nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", USB2_SERVICE);
    kpi_IORegistryEntry_setPropStr(service, "IOUserClientClass", "MalumUsb2UserClient");
    IOService *resources = kpi_IOService_getResourceService();
    if (!resources || !kpi_IOService_attach(service, resources)) return false;
    kpi_IOService_start(service, resources);
    kpi_IOService_registerService(service, 0u);
    klog("[MALUM-USB2] %u ports with EHCI and OHCI for malum_usb2d, memory at 0x%llx, %s\n", USB2_PORTS, pool,
         g_lines ? "with interrupts" : "without interrupts");
    return true;
}

} // namespace malum::usb2
