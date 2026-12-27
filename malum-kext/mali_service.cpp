/* The service "MalumMali" and its user client: mali_uapi.h's calls for the driver in mali_rk3588.cpp. Programs get the same
 * client from the accelerator service (open_client). Everyone may have one: it reaches only the buffers and the address space
 * that it made itself, and surfaces of its own process. */

#include "mali_rk3588.hpp"
#include "mali_surface.hpp"

namespace malum::mali {

namespace {

constexpr uint32_t kServiceSize = 0x180u, kClientSize = 0x200u;
constexpr uint32_t kMapReadOnly = 0x1000u;

CustomMetaClass g_service_meta{}, g_client_meta{};
uint64_t *g_client_vptr = nullptr;
void (*g_client_base_dtor)(void *) = nullptr;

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

uintptr_t owner_of(const void *self) noexcept {
    return reinterpret_cast<uintptr_t>(self);
}

void client_dtor1(void *self) noexcept {
    surface_writer_gone(owner_of(self));
    release_owner(owner_of(self));
    if (g_client_base_dtor) g_client_base_dtor(self);
}
void client_dtor0(void *self) noexcept {
    client_dtor1(self);
    kpi_IOFreeData(self, kClientSize);
}
IOReturn client_close(void *self) noexcept {
    surface_writer_gone(owner_of(self));
    release_owner(owner_of(self));
    kpi_IOService_terminate(static_cast<IOService *>(self), 0u);
    return kIOReturnSuccess;
}

IOReturn client_memory(void *self, uint32_t type, IOOptionBits *options,
                       IOMemoryDescriptor **memory) noexcept {
    if (!options || !memory) return kIOReturnBadArgument;
    *memory = retain_memory(owner_of(self), type);
    if (!*memory) return kIOReturnNotFound;
    *options = (type & MALI_MAP_SYNC) != 0u ? kMapReadOnly : 0u; /* the cache mode is the caller's */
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
    const uintptr_t owner = owner_of(self);
    mali_handle handle{};
    switch (selector) {
    case MALI_DEV_QUERY: {
        mali_dev_info info{};
        return has_output<mali_dev_info>(args) ? output(args, info, dev_query(info)) : kIOReturnBadArgument;
    }
    case MALI_VM_CREATE: {
        mali_vm vm{};
        if (!input(args, vm) || !has_output<mali_vm>(args)) return kIOReturnBadArgument;
        const IOReturn result = vm_create(owner, vm);
        return output(args, vm, result);
    }
    case MALI_VM_DESTROY:
        return input(args, handle) ? vm_destroy(owner, handle.handle) : kIOReturnBadArgument;
    case MALI_BO_CREATE: {
        mali_bo bo{};
        if (!input(args, bo) || !has_output<mali_bo>(args)) return kIOReturnBadArgument;
        const IOReturn result = bo_create(owner, bo);
        return output(args, bo, result);
    }
    case MALI_BO_IMPORT: {
        mali_bo_import import{};
        mali_bo bo{};
        if (!input(args, import) || !has_output<mali_bo>(args)) return kIOReturnBadArgument;
        if (kpi_kauth_getuid() != 0u && import.pid != static_cast<uint32_t>(kpi_proc_selfpid()))
            return kIOReturnNotPrivileged;
        const IOReturn result = bo_import(owner, import, bo);
        return output(args, bo, result);
    }
    case MALI_BO_USER: {
        mali_bo_user user{};
        mali_bo bo{};
        if (!input(args, user) || !has_output<mali_bo>(args)) return kIOReturnBadArgument;
        const IOReturn result = bo_import_user(owner, user, bo);
        return output(args, bo, result);
    }
    case MALI_BO_DESTROY:
        return input(args, handle) ? bo_destroy(owner, handle.handle) : kIOReturnBadArgument;
    case MALI_VM_BIND: {
        mali_vm_bind bind{};
        return input(args, bind) ? vm_bind(owner, bind) : kIOReturnBadArgument;
    }
    case MALI_GROUP_CREATE: {
        mali_group_create group{};
        if (!input(args, group) || !has_output<mali_handle>(args)) return kIOReturnBadArgument;
        const IOReturn result = group_create(owner, group, kpi_kauth_getuid() == 0u, handle.handle);
        return output(args, handle, result);
    }
    case MALI_GROUP_DESTROY:
        return input(args, handle) ? group_destroy(owner, handle.handle) : kIOReturnBadArgument;
    case MALI_GROUP_SUBMIT: {
        mali_group_submit submit{};
        mali_group_job job{};
        if (!input(args, submit) || !has_output<mali_group_job>(args)) return kIOReturnBadArgument;
        const IOReturn result = group_submit(owner, submit, job.seqno);
        return output(args, job, result);
    }
    case MALI_GROUP_STATE: {
        mali_group_state state{};
        if (!input(args, handle) || !has_output<mali_group_state>(args)) return kIOReturnBadArgument;
        const IOReturn result = group_state(owner, handle.handle, state.fatal_queues);
        return output(args, state, result);
    }
    case MALI_HEAP_CREATE: {
        mali_heap_create create{};
        mali_heap heap{};
        if (!input(args, create) || !has_output<mali_heap>(args)) return kIOReturnBadArgument;
        const IOReturn result = heap_create(owner, create, heap);
        return output(args, heap, result);
    }
    case MALI_HEAP_DESTROY:
        return input(args, handle) ? heap_destroy(owner, handle.handle) : kIOReturnBadArgument;
    case MALI_SURFACE_WRITING: {
        mali_surface_writing writing{};
        return input(args, writing) && writing.step <= MALI_WRITING_BEGINS_DISPLAYED
                   ? surface_writing(owner, writing.surface, static_cast<mali_writing_step>(writing.step))
                   : kIOReturnBadArgument;
    }
    case MALI_SURFACE_WAIT: {
        mali_surface_wait wait{};
        return input(args, wait) && wait.count <= MALI_MAX_SURFACES
                   ? surface_wait(wait.surface, wait.count, wait.timeout_us)
                   : kIOReturnBadArgument;
    }
    default:
        return kIOReturnUnsupported;
    }
}

IOReturn new_client4(void *self, task_t task, void *security, uint32_t type,
                     IOUserClient **handler) noexcept {
    return open_client(self, task, security, type, nullptr, handler);
}

} // namespace

IOReturn open_client(void *self, task_t task, void *security, uint32_t type, OSDictionary *properties,
                     IOUserClient **handler) noexcept {
    if (!handler) return kIOReturnBadArgument;
    if (!g_client_vptr) return kIOReturnUnsupported;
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
    *handler = static_cast<IOUserClient *>(memory);
    return kIOReturnSuccess;
}
static void set_word(void *service, const char *key, uint32_t value) noexcept {
    OSData *data = kpi_OSData_withBytes(&value, sizeof(value));
    if (!data) return;
    kpi_IORegistryEntry_setPropObj(service, key, reinterpret_cast<OSObject *>(data));
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(data));
}
bool register_service() noexcept {
    void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool ok =
        g_client_meta.init(MALI_CLIENT_CLASS, &kpi_gMetaClass_IOUserClient, kClientSize, no_alloc) &&
        g_service_meta.init(MALI_SERVICE, &kpi_gMetaClass_IOService, kServiceSize, no_alloc);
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
    set_vslot(vptr, kpi::kSlotNewUserClient5, open_client);
    set_vslot(vptr, kpi::kSlotNewUserClient4, new_client4);

    mem_zero(object, kServiceSize);
    auto *service = static_cast<IOService *>(object);
    kpi_IOService_ctor(service, g_service_meta.as_meta());
    install_vptr(service, vptr);
    kpi_OSMetaClass_instanceConstructed(g_service_meta.as_meta());
    if (!kpi_IOService_init(service, nullptr)) return false;
    /* System Information takes an entry of this name with these properties and a child for the Mac's graphics, as on
     * Apple's own chips. Programs find the service by its class. The handle only has to be the only one of its kind. */
    kpi_IORegistryEntry_setName(service, "sgx", nullptr);
    kpi_IORegistryEntry_setPropStr(service, "device_type", "sgx"); /* and then it looks for its monitors */
    set_word(service, "AAPL,phandle", 0x4d616c69u);
    set_word(service, "vendor-id", 0x13b5u); /* Arm's, as PCI has it */
    if (mali_dev_info info{}; dev_query(info) == kIOReturnSuccess)
        kpi_IORegistryEntry_setPropU64(service, "gpu-core-count",
                                       static_cast<uint64_t>(__builtin_popcountll(info.shader_present)), 32u);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", MALI_SERVICE);
    kpi_IORegistryEntry_setPropStr(service, "IOUserClientClass", MALI_CLIENT_CLASS);
    kpi_IORegistryEntry_setPropStr(service, "model", "Arm Mali-G610 (RK3588)");
    IOService *resources = kpi_IOService_getResourceService();
    if (!resources || !kpi_IOService_attach(service, resources)) return false;
    kpi_IOService_start(service, resources);
    if (void *child = kpi_IOMallocData(kServiceSize)) {
        mem_zero(child, kServiceSize);
        auto *gpu = static_cast<IOService *>(child);
        kpi_IOService_ctor(gpu, &kpi_gMetaClass_IOService);
        kpi_OSMetaClass_instanceConstructed(&kpi_gMetaClass_IOService);
        if (kpi_IOService_init(gpu, nullptr)) {
            kpi_IORegistryEntry_setName(gpu, "mali-g610", nullptr);
            (void)kpi_IOService_attach(gpu, service);
        }
    }
    kpi_IOService_registerService(service, 0u);
    klog("[MALUM-MALI] service registered\n");
    return true;
}

} // namespace malum::mali
