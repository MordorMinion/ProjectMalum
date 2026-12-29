/* RK3588 display for macOS 27.2.1 (vma2): the VOP2 window that the bootloader left on screen.
 *
 * The bootloader sets up HDMI, the video timing on VP0 and a 32-bit window (Esmart0). This driver reads the
 * picture's size and address back from the window registers, gives them to iomfb_rk3588.cpp, and supplies the
 * vertical sync and the page flip. Register layout: Linux rockchip_drm_vop2.h.
 *
 * The desktop may have another size than the monitor's picture: the window is stretched then (vop_scale.hpp), and the signal
 * stays the same.
 *
 * What the monitor is comes from its EDID (hdmi_rk3588.cpp), also when another one is plugged in. The mode stays the
 * bootloader's: that one chooses what the monitor prefers. */

#include "display_rk3588.hpp"
#include "display_edid.hpp"
#include "hdmi_audio_bcm2712.hpp"
#include "hdmi_rk3588.hpp"
#include "iomfb_rk3588.hpp"
#include "malum_platform.hpp"
#include "rk3588_env.hpp"
#include "rk3588_iommu.hpp"
#include "vdec_mmu.hpp"
#include "vma2_kpi.hpp"
#include "vop_scale.hpp"

namespace malum::display {

namespace {

constexpr uint32_t kCfgDone = 0x000u;
constexpr uint32_t kVersion = 0x004u;
constexpr uint32_t kVp0IntClear = 0x0a4u;
constexpr uint32_t kVp0IntRaw = 0x0acu;
constexpr uint32_t kVp0Ctrl = 0xc00u;
constexpr uint32_t kVp0Table = 0xc10u,
                   kVp0TableAddress = 0xc20u; // the 3D LUT: its switches, and where it is in memory
constexpr uint32_t kTableOn = 1u << 0, kTableUpdate = 1u << 2;
/* Reading tables from memory: a switch of its own, and the number of these reads on the bus, which no window has */
constexpr uint32_t kTableReads = 0x024u, kTableReadsMask = 0xf3u, kTableReadsOn = 0xdu << 4 | 1u << 0;
constexpr uint32_t kVp0HTotal = 0xc48u, kVp0VTotal = 0xc50u; // bits 28:16
constexpr uint32_t kWinCtrl = 0x1810u;                       // bit 0: on, bits 5:1: format, 0 = ARGB8888
constexpr uint32_t kWinAddress = 0x1814u;
constexpr uint32_t kWinStride = 0x181cu; // bits 15:0, 32-bit words
constexpr uint32_t kWinSize = 0x1820u;   // (height - 1) << 16 | (width - 1)

constexpr uint32_t kWinShown = 0x1824u; // the same on the monitor
constexpr uint32_t kWinScale = 0x1830u, kWinFactors = 0x1834u;

/* The controller's two IOMMUs, one for each of its ways to the memory. Off at first: its addresses are the memory's then. */
constexpr uint32_t kIommu[] = {0x7e00u, 0x7f00u};
constexpr uint32_t kOwnTables = 32u;

constexpr uint32_t kRk3588Version = 0x40176786u;
constexpr uint32_t kFrameStart = 1u << 0;
constexpr uint32_t kVp0Standby = 1u << 31;
constexpr uint32_t kVp0 = 1u << 0; // in kCfgDone: set until the frame start that takes the settings over
constexpr uint32_t kCommitVp0 = 1u << 15 | kVp0 << 16 | kVp0;
constexpr uint64_t kFramesBytes = 48u << 20;
/* The colour tables lie at the end of the frames' memory, which the IOMMUs show to the controller at its own address. One after
 * the other, because the controller may still read the last one. */
constexpr uint32_t kColorTables = 4u, kTableRoom = 0x2000u;
static_assert(colors::Table::kBytes <= kTableRoom);
constexpr uint32_t kProviderSize = 0x180u;

MmioRegion g_vop{};
uint32_t g_base = 0u;
uint32_t g_frame_bytes = 0u;
bool g_resized = false; /* to be taken over by the next flip */
uint32_t g_size = 0u, g_words = 0u;
vop::Scale g_scale{};
CustomMetaClass g_meta{};

platform::UncachedDmaRegion g_table_memory{};
vdec::Tables *g_tables = nullptr;
uint32_t g_directory = 0u;

uint8_t g_edid[hdmi::kEdidBytes]{};
uint32_t g_edid_bytes = 0u;
mbox::EdidMode g_monitor{};
iomfb::Scanout g_scanout{};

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

bool resize(uint32_t width, uint32_t height, uint32_t &stride) noexcept {
    const uint32_t shown = g_vop.rd32(kWinShown), bytes = (width * 4u + 63u) & ~63u;
    vop::Scale next{};
    if (static_cast<uint64_t>(bytes) * height > g_frame_bytes - kColorTables * kTableRoom ||
        !vop::scale(width, height, (shown & 0x1fffu) + 1u, (shown >> 16 & 0x1fffu) + 1u, next))
        return false;
    g_scale = next;
    g_size = (height - 1u) << 16 | (width - 1u);
    g_words = bytes / 4u;
    g_resized = true;
    stride = bytes;
    klog("[MALUM-RKDISP] desktop of %ux%u, shown in %ux%u\n", width, height, (shown & 0x1fffu) + 1u,
         (shown >> 16 & 0x1fffu) + 1u);
    return true;
}

/* A read that found no page: the row on the monitor has other pixels then. */
void report_faults() noexcept {
    static uint32_t reports = 0u;
    for (uint32_t at : kIommu) {
        const iommu::Fault fault = iommu::take_fault(g_vop, at);
        if (!fault.page && !fault.bus) continue;
        if (reports >= 8u) continue;
        ++reports;
        klog("[MALUM-RKDISP] IOMMU 0x%x: %s at 0x%x, status 0x%x\n", at,
             fault.page ? "no page" : "a bus error", fault.address, g_vop.rd32(at + iommu::reg::status));
    }
}

void flip(uint32_t index) noexcept {
    if (g_tables) report_faults();
    if (g_resized) { /* all of it takes effect together, at the next frame */
        g_resized = false;
        g_vop.wr32(kWinCtrl, (g_vop.rd32(kWinCtrl) & ~vop::kRegionMask) | g_scale.region);
        g_vop.wr32(kWinStride, (g_vop.rd32(kWinStride) & 0xffff0000u) | g_words);
        g_vop.wr32(kWinSize, g_size);
        g_vop.wr32(kWinScale, g_scale.control);
        g_vop.wr32(kWinFactors, g_scale.factors);
    }
    g_vop.wr32(kWinAddress, g_base + index * g_frame_bytes);
    g_vop.wr32(kCfgDone, kCommitVp0);
}

volatile uint64_t *g_colors = nullptr;
uint32_t g_colors_at = 0u, g_colors_next = 0u;

void set_colors(const colors::Colors &wanted) noexcept {
    if (wanted.plain()) {
        g_vop.wr32(kVp0Table, 0u);
    } else {
        const uint32_t offset = g_colors_next * kTableRoom;
        g_colors_next = (g_colors_next + 1u) % kColorTables;
        volatile uint64_t *table = g_colors + offset / sizeof(uint64_t);
        colors::Table::make(wanted, [&](uint32_t n, uint64_t low, uint64_t high) noexcept {
            table[2u * n] = low;
            table[2u * n + 1u] = high;
        });
        platform::dsb_sy();
        g_vop.wr32(kVp0TableAddress, g_colors_at + offset);
        g_vop.wr32(kVp0Table, kTableOn | kTableUpdate);
    }
    g_vop.wr32(kCfgDone, kCommitVp0);
}

/* The controller reads through its IOMMUs from now on. All that it may read before the next flip, the bootloader's picture among
 * it, and both frames keep their addresses. */
bool start_iommu(uint64_t shown, uint64_t shown_bytes, uint64_t frames_bytes) noexcept {
    g_tables = static_cast<vdec::Tables *>(kpi_IOMallocData(sizeof(vdec::Tables)));
    if (!g_tables || !g_table_memory.alloc(kOwnTables * vdec::kPageBytes, 0x4000u)) return false;
    g_tables->words = g_table_memory.as<volatile uint32_t>();
    g_tables->pa = g_table_memory.phys;
    for (uint32_t i = 0u; i < vdec::kTables; ++i)
        g_tables->used[i] = i < kOwnTables ? 0u : 1u;
    g_directory = vdec::table_take(*g_tables);
    const uint64_t first = shown & ~uint64_t{vdec::kPageBytes - 1u};
    if (!vdec::mmu_map(*g_tables, g_directory, static_cast<uint32_t>(first), first,
                       shown + shown_bytes - first) ||
        !vdec::mmu_map(*g_tables, g_directory, g_base, g_base, frames_bytes))
        return false;
    platform::dsb_sy();
    const uint64_t table = g_tables->pa + uint64_t{g_directory} * vdec::kPageBytes;
    KernelEnv env;
    for (uint32_t at : kIommu)
        if (!iommu::start(g_vop, at, table, env)) {
            klog("[MALUM-RKDISP] no IOMMU at 0x%x: status 0x%x\n", at, g_vop.rd32(at + iommu::reg::status));
            return false;
        }
    return true;
}

bool pages(uint32_t index, uint32_t offset, uint64_t pa, uint32_t size) noexcept {
    if (index > 1u || offset > g_frame_bytes || size > g_frame_bytes - offset) return false;
    const uint32_t address = g_base + index * g_frame_bytes + offset;
    return vdec::mmu_map(*g_tables, g_directory, address, pa != 0u ? pa : address, size);
}

void pages_set() noexcept {
    platform::dsb_sy();
    for (uint32_t at : kIommu)
        iommu::forget(g_vop, at);
}

/* The monitor's name, size and colours for macOS */
void describe_monitor(iomfb::Scanout &so) noexcept {
    g_monitor = {};
    const bool known = g_edid_bytes != 0u && mbox::parse_edid_full(g_edid, g_edid_bytes, g_monitor);
    so.edid = known ? g_edid : nullptr;
    so.manufacturer = known ? g_monitor.manufacturer : "";
    so.product_name = known && g_monitor.monitor_name[0] != 0 ? g_monitor.monitor_name : "HDMI";
    so.width_cm = g_monitor.width_cm;
    so.height_cm = g_monitor.height_cm;
    if (known)
        klog("[MALUM-RKDISP] monitor %s \"%s\", %u x %u cm, EDID of %u bytes, prefers %ux%u\n",
             so.manufacturer, so.product_name, so.width_cm, so.height_cm, g_edid_bytes, g_monitor.width,
             g_monitor.height);
    else
        klog("[MALUM-RKDISP] %s\n", hdmi::connected() ? "monitor without a readable EDID" : "no monitor");
}

/* While no monitor is there macOS keeps its desktop, as it would lose the windows' places otherwise. */
void watch_monitor(void *) noexcept {
    bool was = hdmi::connected();
    for (;;) {
        kpi_IOSleep(500u);
        const bool now = hdmi::connected();
        if (now == was) continue;
        kpi_IOSleep(300u); /* the contacts, and the monitor's memory */
        if (hdmi::connected() != now) continue;
        was = now;
        if (!now) {
            klog("[MALUM-RKDISP] monitor unplugged\n");
            hdmi_audio::invalidate_link(0u);
            continue;
        }
        uint8_t edid[hdmi::kEdidBytes];
        const uint32_t bytes = hdmi::read_edid(edid);
        bool same = bytes == g_edid_bytes;
        for (uint32_t i = 0u; i < bytes; ++i)
            same = same && edid[i] == g_edid[i];
        klog("[MALUM-RKDISP] %s monitor plugged in\n", same ? "the same" : "another");
        hdmi_audio::sink_ready(0u, edid, bytes, 0u);
        if (same) continue;
        mem_copy(g_edid, edid, sizeof(edid));
        g_edid_bytes = bytes;
        describe_monitor(g_scanout);
        iomfb::reconfigure(g_scanout, true);
    }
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
    if ((vop & 0xffffu) != 0u || vop > 0xffffffffu || !g_vop.map(vop, 0x8000u) ||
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
    const uint64_t booted = g_base;
    bool two = false;
    if (frames != 0u) {
        two = (frames & 0xffffu) == 0u && frames + kFramesBytes <= 0x100000000ULL &&
              2ULL * (g_frame_bytes + kColorTables * kTableRoom) <= kFramesBytes;
        if (two) {
            g_base = static_cast<uint32_t>(frames);
            g_frame_bytes = static_cast<uint32_t>(kFramesBytes / 2u); /* room for a larger desktop */
            g_colors_at = static_cast<uint32_t>(frames + kFramesBytes - kColorTables * kTableRoom);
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

    const bool monitor = hdmi::start();
    if (monitor) g_edid_bytes = hdmi::read_edid(g_edid);
    if (monitor && hdmi::connected())
        hdmi_audio::capture_boot_sink(0u, g_edid, g_edid_bytes, 0u, nullptr);
    else
        hdmi_audio::invalidate_link(0u);
    iomfb::Scanout &so = g_scanout;
    describe_monitor(so);
    const uint32_t h_total = g_vop.rd32(kVp0HTotal) >> 16 & 0x1fffu,
                   v_total = g_vop.rd32(kVp0VTotal) >> 16 & 0x1fffu;
    uint32_t khz = hdmi::counted_khz();
    for (uint32_t i = 0u; i < g_monitor.timing_count; ++i) {
        const mbox::EdidTiming &t = g_monitor.timings[i];
        if (t.width == width && t.height == height && t.width + t.h_blank == h_total &&
            t.height + t.v_blank == v_total)
            khz = t.pclk_hz / 1000u;
    }
    hdmi::g_pixel_khz = khz;
    const uint32_t refresh = hdmi::refresh_mhz(khz, h_total, v_total);

    so.pixels = reinterpret_cast<uint8_t *>(va);
    so.width = width;
    so.height = height;
    so.stride = stride;
    so.frame_bytes = g_frame_bytes;
    so.double_buffered = two;
    so.threaded = true;
    so.flip = flip;
    uint32_t scaled = 1u;
    (void)kpi_PE_parse_boot_argn("malum_scaled", &scaled, sizeof(scaled));
    so.resize = two && scaled != 0u ? resize : nullptr;
    so.hidpi_modes = so.resize != nullptr;
    uint32_t direct = 1u;
    (void)kpi_PE_parse_boot_argn("malum_vop_direct", &direct, sizeof(direct));
    if (two && direct != 0u &&
        start_iommu(booted, static_cast<uint64_t>(stride) * height, 2ULL * g_frame_bytes)) {
        so.pages = pages;
        so.pages_set = pages_set;
    }
    uint32_t tables = 1u;
    (void)kpi_PE_parse_boot_argn("malum_vop_colors", &tables, sizeof(tables));
    if (two && tables != 0u) {
        g_colors = reinterpret_cast<volatile uint64_t *>(va + (g_colors_at - g_base));
        g_vop.wr32(kTableReads, (g_vop.rd32(kTableReads) & ~kTableReadsMask) | kTableReadsOn);
        so.colors = set_colors;
    }
    so.wait_vsync = wait_vsync;
    so.lock = kpi_IOLockAlloc();
    so.refresh_mhz = refresh >= 23000u && refresh <= 240000u ? refresh : 60000u;
    so.connected_at_boot = true;
    const bool ok = iomfb::start(prov, so) != nullptr;
    klog("[MALUM-RKDISP] %ux%u at %u.%03u Hz, %u kHz, stride %u at 0x%x, %s: %s\n", width, height,
         so.refresh_mhz / 1000u, so.refresh_mhz % 1000u, khz, stride, g_base,
         two ? "two frames" : "one frame", ok ? "started" : "failed");
    if (ok && monitor) (void)kpi_IOCreateThread(watch_monitor, nullptr);
    return ok;
}

} // namespace malum::display
