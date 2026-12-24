/* RK3588 display for macOS 27.2.1 (vma2): the VOP2 window that the bootloader left on screen.
 *
 * The bootloader sets up HDMI, the video timing on VP0 and a 32-bit window (Esmart0). This driver reads the
 * picture's size and address back from the window registers, gives them to iomfb_rk3588.cpp, and supplies the
 * vertical sync and the page flip. Register layout: Linux rockchip_drm_vop2.h. */

#include "display_rk3588.hpp"
#include "iomfb_rk3588.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace malum::display {

namespace {

constexpr uint32_t kCfgDone = 0x000u;
constexpr uint32_t kVersion = 0x004u;
constexpr uint32_t kVp0IntClear = 0x0a4u;
constexpr uint32_t kVp0IntRaw = 0x0acu;
constexpr uint32_t kVp0Ctrl = 0xc00u;
constexpr uint32_t kWinCtrl = 0x1810u; // bit 0: on, bits 5:1: format, 0 = ARGB8888
constexpr uint32_t kWinAddress = 0x1814u;
constexpr uint32_t kWinStride = 0x181cu; // bits 15:0, 32-bit words
constexpr uint32_t kWinSize = 0x1820u;   // (height - 1) << 16 | (width - 1)

constexpr uint32_t kRk3588Version = 0x40176786u;
constexpr uint32_t kFrameStart = 1u << 0;
constexpr uint32_t kVp0Standby = 1u << 31;
constexpr uint32_t kVp0 = 1u << 0; // in kCfgDone: set until the frame start that takes the settings over
constexpr uint32_t kCommitVp0 = 1u << 15 | kVp0 << 16 | kVp0;
constexpr uint64_t kFramesBytes = 16u << 20;
constexpr uint32_t kProviderSize = 0x180u;

MmioRegion g_vop{};
uint32_t g_base = 0u;
uint32_t g_frame_bytes = 0u;
CustomMetaClass g_meta{};

const OSMetaClass *prov_getMetaClass(const void *) noexcept {
    return g_meta.as_meta();
}
void dtor_noop(void *) noexcept {}
OSObject *alloc_null(const OSMetaClass *) noexcept {
    return nullptr;
}

/* The next frame start at which the controller has taken over what flip() set: until then it reads the old frame. */
bool wait_vsync() noexcept {
    g_vop.wr32(kVp0IntClear, kFrameStart << 16 | kFrameStart);
    for (uint32_t ms = 0u; ms < 50u; ++ms) {
        if (g_vop.rd32(kVp0IntRaw) & kFrameStart) {
            if ((g_vop.rd32(kCfgDone) & kVp0) == 0u) return true;
            g_vop.wr32(kVp0IntClear, kFrameStart << 16 | kFrameStart);
        }
        kpi_IOSleep(1u);
    }
    return false;
}

void flip(uint32_t index) noexcept {
    g_vop.wr32(kWinAddress, g_base + index * g_frame_bytes);
    g_vop.wr32(kCfgDone, kCommitVp0);
}

IOService *make_provider(uint32_t width, uint32_t height) noexcept {
    void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool ok = g_meta.init("MalumRK3588Display", &kpi_gMetaClass_IOService, kProviderSize, alloc_null);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    if (!ok) return nullptr;
    uint64_t *vptr = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    void *obj = kpi_IOMallocData(kProviderSize);
    if (!vptr || !obj) return nullptr;
    set_vslot(vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(vptr, kpi::kSlotGetMetaClass, prov_getMetaClass);
    kpi_bzero(obj, kProviderSize);
    auto *prov = static_cast<IOService *>(obj);
    kpi_IOService_ctor(prov, g_meta.as_meta());
    install_vptr(prov, vptr);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!kpi_IOService_init(prov, nullptr)) return nullptr;
    kpi_IORegistryEntry_setName(prov, "MalumRK3588Display", nullptr);
    kpi_IORegistryEntry_setPropStr(prov, "IOClass", "MalumRK3588Display");
    kpi_IORegistryEntry_setPropStr(prov, "device_type", "display");
    kpi_IORegistryEntry_setPropU64(prov, "AAPL,boot-display", 1u, 32u);
    kpi_IORegistryEntry_setPropU64(prov, "width", width, 32u);
    kpi_IORegistryEntry_setPropU64(prov, "height", height, 32u);
    IOService *resources = kpi_IOService_getResourceService();
    if (!resources || !kpi_IOService_attach(prov, resources)) return nullptr;
    kpi_IOService_start(prov, resources);
    kpi_IOService_registerService(prov, 0u);
    return prov;
}

} // namespace

bool register_rk3588_display(uint64_t vop, uint64_t frames) noexcept {
    if ((vop & 0xffffu) != 0u || vop > 0xffffffffu || !g_vop.map(vop, 0x2000u) ||
        g_vop.rd32(kVersion) != kRk3588Version) {
        klog("[MALUM-RKDISP] no RK3588 display controller at 0x%llx\n", static_cast<unsigned long long>(vop));
        return false;
    }
    const uint32_t ctrl = g_vop.rd32(kWinCtrl);
    const uint32_t size = g_vop.rd32(kWinSize);
    const uint32_t width = (size & 0x1fffu) + 1u;
    const uint32_t height = (size >> 16 & 0x1fffu) + 1u;
    const uint32_t stride = (g_vop.rd32(kWinStride) & 0xffffu) * 4u;
    g_base = g_vop.rd32(kWinAddress);
    if ((g_vop.rd32(kVp0Ctrl) & kVp0Standby) != 0u || (ctrl & 0x3fu) != 1u || width < 640u || height < 480u ||
        stride < width * 4u || (g_base & 0xfffu) != 0u || g_base == 0u) {
        klog("[MALUM-RKDISP] the bootloader left no usable picture: window 0x%x size 0x%x at 0x%x\n", ctrl,
             size, g_base);
        return false;
    }
    g_frame_bytes = stride * height;
    bool two = false;
    if (frames != 0u) {
        two = (frames & 0xffffu) == 0u && frames + kFramesBytes <= 0x100000000ULL &&
              2ULL * g_frame_bytes <= kFramesBytes;
        if (two) {
            g_base = static_cast<uint32_t>(frames);
        } else {
            klog("[MALUM-RKDISP] malum_vop_fb=0x%llx is not usable\n",
                 static_cast<unsigned long long>(frames));
        }
    }

    const int krc = kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOMobileGraphicsFamily");
    if (krc != 0) {
        klog("[MALUM-RKDISP] IOMobileGraphicsFamily: 0x%x\n", static_cast<uint32_t>(krc));
        return false;
    }
    IOMemoryDescriptor *md = kpi_IOMemoryDescriptor_withPhysicalAddress(
        g_base, static_cast<uint64_t>(g_frame_bytes) * (two ? 2u : 1u), kIODirectionInOut);
    constexpr uint32_t kIOMapWriteCombineCache = 0x400u;
    IOMemoryMap *map = md ? kpi_IOMemoryDescriptor_map(md, kIOMapWriteCombineCache) : nullptr;
    const uintptr_t va = map ? kpi_IOMemoryMap_getVirtualAddress(map) : 0u;
    IOService *prov = va ? make_provider(width, height) : nullptr;
    if (!prov) {
        klog("[MALUM-RKDISP] could not map or publish the framebuffer\n");
        return false;
    }

    iomfb::Scanout so{};
    so.pixels = reinterpret_cast<uint8_t *>(va);
    so.width = width;
    so.height = height;
    so.stride = stride;
    so.frame_bytes = g_frame_bytes;
    so.double_buffered = two;
    so.threaded = true;
    so.flip = flip;
    so.wait_vsync = wait_vsync;
    so.lock = kpi_IOLockAlloc();
    so.refresh_mhz = 60000u;
    so.manufacturer = "";
    so.product_name = "HDMI";
    so.connected_at_boot = true;
    const bool ok = iomfb::start(prov, so) != nullptr;
    klog("[MALUM-RKDISP] %ux%u stride %u at 0x%x, %s: %s\n", width, height, stride, g_base,
         two ? "two frames" : "one frame", ok ? "started" : "failed");
    return ok;
}

} // namespace malum::display
