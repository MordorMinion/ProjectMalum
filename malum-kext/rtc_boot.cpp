/*
 * Project Malum: the IORTC of RK3588 boards.
 *
 * It counts by itself from a date that it gets at boot: the clock chip's, with rtc_rk3588.cpp, or the boot-arg
 * `malum_epoch=`, since without a clock macOS starts in 1970, before every certificate is valid. A new time set by macOS
 * goes to the chip and lasts until the next boot without one. The registration follows rtc_bcm2712.cpp.
 */

#include "rtc_boot.hpp"
#include "rtc_policy.hpp"
#include "rtc_rk3588.hpp"
#include "vma2_kpi.hpp"

namespace malum::rtc {

namespace {

inline constexpr uint32_t kInstanceSize = 0x200u;

CustomMetaClass g_meta{};
uint64_t *g_vptr = nullptr;
IOService *g_svc = nullptr;
int64_t g_offset_us = 0; /* calendar time minus uptime */
WriteLimiter g_write_limiter{};
JumpGuard g_jump_guard{};

int64_t uptime_us() noexcept {
    return static_cast<int64_t>(now_usec());
}

uint64_t calendar_us() noexcept {
    const int64_t t = __atomic_load_n(&g_offset_us, __ATOMIC_RELAXED) + uptime_us();
    return t > 0 ? static_cast<uint64_t>(t) : 0u;
}

void set_calendar(uint64_t secs, uint32_t microsecs) noexcept {
    if (secs > 0xFFFFFFFFull || microsecs >= 1000000u) return;
    __atomic_store_n(&g_offset_us, static_cast<int64_t>(secs * 1000000ull + microsecs) - uptime_us(),
                     __ATOMIC_RELAXED);
}

/* From macOS: the calendar, and the chip by the same rules as on the Raspberry Pi */
void new_time(uint64_t secs, uint32_t microsecs) noexcept {
    if (secs > 0xFFFFFFFFull || microsecs >= 1000000u) return;
    set_calendar(secs, microsecs);
    const uint64_t now = now_usec();
    const auto epoch = static_cast<uint32_t>(secs + (microsecs >= 500000u ? 1u : 0u));
    if (!g_jump_guard.may_store(epoch, now) || !g_write_limiter.should_write(epoch, now)) return;
    if (!store_chip(epoch)) return;
    g_write_limiter.record(epoch, now);
    if (g_svc)
        kpi_IORegistryEntry_setPropU64(g_svc, "RTCEpochSeconds", epoch, 64u); /* what the chip got last */
}

const OSMetaClass *get_meta_class(const void *) noexcept {
    return g_meta.as_meta();
}
OSObject *alloc_null(const OSMetaClass *) noexcept {
    return nullptr;
}
void dtor_noop(void *) noexcept {}
long get_gmt(void *) noexcept {
    return static_cast<long>(calendar_us() / 1000000u);
}
void set_gmt(void *, long secs) noexcept {
    if (secs >= 0) new_time(static_cast<uint64_t>(secs), 0u);
}
/* The interface's names say microseconds, but macOS 27 means nanoseconds: clock_initialize_calendar() divides by 1000. */
void get_utc(void *, unsigned long *secs, unsigned int *nanosecs) noexcept {
    const uint64_t t = calendar_us();
    if (secs) *secs = static_cast<unsigned long>(t / 1000000u);
    if (nanosecs) *nanosecs = static_cast<unsigned int>(t % 1000000u * 1000u);
}
void set_utc(void *, unsigned long secs, unsigned int nanosecs) noexcept {
    new_time(secs, nanosecs / 1000u);
}
void set_alarm_enable(void *, uint32_t) noexcept {}

} // namespace

bool register_boot_clock(uint64_t epoch) noexcept {
    if (g_svc) return true;
    /* The boot-arg is older than now. A chip that is behind it holds a wrong time. */
    const uint32_t chip = read_chip();
    const bool from_chip = epoch_plausible(chip) && chip >= epoch;
    if (from_chip) {
        epoch = chip;
        g_jump_guard.start(chip, now_usec());
    } else if (chip != 0u) {
        klog("[MALUM-RTC] the clock chip's %u is not taken\n", chip);
    }
    if (epoch > 0xFFFFFFFFull || !epoch_plausible(static_cast<uint32_t>(epoch))) {
        klog("[MALUM-RTC] malum_epoch=%llu is not a date after this software was made; clock not set\n",
             epoch);
        return false;
    }
    {
        void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
        const bool ok = g_meta.init("MalumBootRTC", &kpi_gMetaClass_IORTC, kInstanceSize, alloc_null);
        if (mod) kpi_OSMetaClass_postModLoad(mod);
        if (!ok) return false;
    }
    g_vptr = clone_vtable(kpi_vtable_IORTC, kpi::kVtableSlotsIORTC);
    void *obj = kpi_IOMallocData(kInstanceSize);
    IOService *resources = kpi_IOService_getResourceService();
    if (!g_vptr || !obj || !resources) return false;
    set_vslot(g_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(g_vptr, kpi::kSlotGetMetaClass, get_meta_class);
    set_vslot(g_vptr, kpi::kSlotRtcGetGMTTimeOfDay, get_gmt);
    set_vslot(g_vptr, kpi::kSlotRtcSetGMTTimeOfDay, set_gmt);
    set_vslot(g_vptr, kpi::kSlotRtcGetUTCTimeOfDay, get_utc);
    set_vslot(g_vptr, kpi::kSlotRtcSetUTCTimeOfDay, set_utc);
    set_vslot(g_vptr, kpi::kSlotRtcSetAlarmEnable, set_alarm_enable);

    mem_zero(obj, kInstanceSize);
    auto *svc = static_cast<IOService *>(obj);
    kpi_IORTC_ctor(svc, g_meta.as_meta());
    install_vptr(svc, g_vptr);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!kpi_IOService_init(svc, nullptr) || !kpi_IOService_attach(svc, resources)) return false;
    kpi_IORegistryEntry_setName(svc, "MalumBootRTC", nullptr);
    kpi_IORegistryEntry_setPropU64(svc, "RTCFromChip", from_chip, 32u);

    /* The uptime counts from the board's reset, not from the loader's date, so that date is taken as now: the
     * clock is behind by the time the kernel needed to get here, and never ahead. */
    set_calendar(epoch, 0u);
    kpi_IOService_start(svc, resources);
    kpi_IOService_registerService(svc, 0u);
    kpi_IOService_publishResource("IORTC", reinterpret_cast<OSObject *>(svc));
    g_svc = svc;
    kpi_clock_initialize_calendar();
    klog("[MALUM-RTC] clock starts at %llu, from %s\n", epoch,
         from_chip ? "the clock chip" : "the boot-arg malum_epoch");
    return true;
}

} // namespace malum::rtc
