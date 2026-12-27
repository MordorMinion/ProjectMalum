/* The accelerator service for boards without a V3D (see accel_rk3588.hpp).
 *
 * Metal's MTLIOAccelDevice creates one device for each IOAccelerator in the I/O Registry and loads the bundle
 * that "MetalPluginName" names from /Library/GPUBundles. The device opens a user client, so there has to be
 * one, but nothing is behind it: IOUserClient's own externalMethod() refuses every call. With MALI_CLIENT_TYPE it is the
 * Mali's, and with VDEC_CLIENT_TYPE the video decoder's. */

#include "accel_rk3588.hpp"
#include "mali_rk3588.hpp"
#include "v3d_service_class.hpp"
#include "vdec_rk3588.hpp"
#include "vdec_uapi.h"

namespace malum::accel {

namespace {

constexpr uint32_t kServiceSize = 0x400u, kClientSize = 0x200u;

v3d_svc::ServiceClass<kServiceSize> g_service{};
v3d_svc::ServiceClass<kClientSize> g_client{};
v3d_svc::Publication g_live{};
void (*g_client_base_dtor)(void *) = nullptr;

const OSMetaClass *service_meta(const void *) noexcept {
    return g_service.type.as_meta();
}
const OSMetaClass *client_meta(const void *) noexcept {
    return g_client.type.as_meta();
}
OSObject *no_alloc(const OSMetaClass *) noexcept {
    return nullptr;
}
void no_dtor(void *) noexcept {}

void client_dtor0(void *self) noexcept {
    if (g_client_base_dtor) g_client_base_dtor(self);
    kpi_IOFreeData(self, kClientSize);
}
IOReturn client_close(void *self) noexcept {
    kpi_IOService_terminate(static_cast<IOService *>(self), 0u);
    return kIOReturnSuccess;
}

IOReturn new_client5(void *self, task_t task, void *security_id, uint32_t type, OSDictionary *properties,
                     IOUserClient **handler) noexcept {
    if (type == MALI_CLIENT_TYPE)
        return mali::open_client(self, task, security_id, type, properties, handler);
    if (type == VDEC_CLIENT_TYPE)
        return vdec::open_client(self, task, security_id, type, properties, handler);
    if (type == kSurfaceClientType)
        return open_surface_client(static_cast<IOService *>(self), task, security_id, type, properties,
                                   handler);
    return g_client.open(static_cast<IOService *>(self), handler, [&](IOService *client) {
        return kpi_IOUserClient_initWithTask4(client, task, security_id, type, properties);
    });
}
IOReturn new_client4(void *self, task_t task, void *security_id, uint32_t type,
                     IOUserClient **handler) noexcept {
    return new_client5(self, task, security_id, type, nullptr, handler);
}

/* Metal asks IOGPU subclasses for more, so use that class when macOS has it. */
struct Base {
    const OSMetaClass *meta;
    const uint64_t *table;
    uint32_t slots;
    decltype(&kpi_IOGPU_ctor) construct;
};
Base base_class() noexcept {
    const int status = kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
    if (!status && *reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOGPU))
        return {&kpi_gMetaClass_IOGPU, kpi_vtable_IOGPU, kpi::kVtableSlotsIOGPU, kpi_IOGPU_ctor};
    return {&kpi_gMetaClass_IOAccelerator, kpi_vtable_IOAccelerator, kpi::kVtableSlotsIOAccelerator,
            kpi_IOAccelerator_ctor};
}

IOService *publish(bool gpu) noexcept {
    const Base base = base_class();
    void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool ok =
        g_client.type.init("MalumAcceleratorClient", &kpi_gMetaClass_IOUserClient, kClientSize, no_alloc) &&
        surface_client_ready() && g_service.type.init("MalumAccelerator", base.meta, kServiceSize, no_alloc);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    if (!ok) return nullptr;

    const bool client_ok =
        g_client.prepare(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient, [](uint64_t *m) {
            g_client_base_dtor = reinterpret_cast<void (*)(void *)>(m[kpi::kSlotDtorD1]);
            set_vslot(m, kpi::kSlotDtorD0, client_dtor0);
            set_vslot(m, kpi::kSlotGetMetaClass, client_meta);
            set_vslot(m, kpi::kSlotUCClientClose, client_close);
        });
    const bool service_ok = g_service.prepare(base.table, base.slots, [](uint64_t *m) {
        set_vslot(m, kpi::kSlotDtorD1, no_dtor);
        set_vslot(m, kpi::kSlotDtorD0, no_dtor);
        set_vslot(m, kpi::kSlotGetMetaClass, service_meta);
        set_vslot(m, kpi::kSlotNewUserClient4, new_client4);
        set_vslot(m, kpi::kSlotNewUserClient5, new_client5);
    });
    IOService *service = client_ok && service_ok ? g_service.create(base.construct) : nullptr;
    /* Not below the GPU's service: System Information would call a GPU with a Metal plug-in one of Apple's. */
    IOService *resources = kpi_IOService_getResourceService();
    if (!service || !resources || !kpi_IOService_init(service, nullptr)) return nullptr;

    kpi_IORegistryEntry_setName(service, "MalumAccelerator", nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", "MalumAccelerator");
    kpi_IORegistryEntry_setPropStr(service, "IOMatchCategory", "IOAccelerator");
    kpi_IORegistryEntry_setPropStr(service, "IOUserClientClass", "MalumAcceleratorClient");
    kpi_IORegistryEntry_setPropStr(service, "MetalPluginName", "MalumGpudMetal");
    kpi_IORegistryEntry_setPropStr(service, "MetalPluginClassName", "MalumV3DMTLDevice");
    /* Apple's OpenGL on top of Metal. It ends the program on a GPU of a maker it doesn't know; the
     * Metal driver's -vendorName tells it which one to treat this GPU as. The CPU renderer has no
     * such driver, and OpenGL then uses its own software renderer. */
    if (gpu) kpi_IORegistryEntry_setPropStr(service, "IOGLBundleName", "AppleMetalOpenGLRenderer");
    kpi_IORegistryEntry_setPropStr(service, "model",
                                   gpu ? "Arm Mali-G610 (RK3588)" : "Malum CPU renderer (no GPU)");
    if (mali_dev_info info{};
        gpu && mali::dev_query(info) == kIOReturnSuccess) /* System Information shows it */
        kpi_IORegistryEntry_setPropU64(service, "gpu-core-count",
                                       static_cast<uint64_t>(__builtin_popcountll(info.shader_present)), 32u);
    kpi_IORegistryEntry_setPropU64(service, "IOAccelRevision", 2ULL, 32u);
    kpi_IORegistryEntry_setPropU64(service, "IOAcceleratorTypes", 1ULL, 32u);
    if (!kpi_IOService_attach(service, resources)) return nullptr;
    kpi_IOService_start(service, resources);
    kpi_IOService_registerService(service, 0u);
    return service;
}

} // namespace

bool register_accelerator(bool gpu) noexcept {
    const bool ok = g_live.install([gpu]() noexcept { return publish(gpu); });
    klog("[MALUM-ACCEL] accelerator for malum_gpud (%s): %s\n", gpu ? "Mali" : "CPU",
         ok ? "registered" : "failed");
    return ok;
}

} // namespace malum::accel
