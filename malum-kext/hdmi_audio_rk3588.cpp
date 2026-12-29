// SPDX-License-Identifier: MIT
/* The hardware side of hdmi_audio_engine.cpp for the RK3588: DMAC2 (PL330) feeds I2S5 from a ring in memory, and
 * I2S5 feeds the HDMI0 transmitter, which the bootloader has set up together with the picture. It implements the functions
 * of hdmi_audio_internal.hpp that hdmi_audio_hw.cpp has for the Raspberry Pi 5 (build_malum_kext.py takes one or the
 * other), so its names fit the Pi's hardware better.
 *
 * The hardware: rk3588_ring_dma.hpp, rk3588_i2s_out.hpp and rk3588_hdmi_sound.hpp, a clean-room version (docs/rk3588/clean-room/sound.md).
 *
 * The transmitter measures what arrives, so the path can be checked without ears: the CTS value that it works out for the sink is
 * 148500 for 48 kHz with 1920x1080 at 60 Hz. */

#include "hdmi_audio_bcm2712.hpp"
#include "hdmi_audio_internal.hpp"
#include "hdmi_rk3588.hpp"
#include "jack_rk3588.hpp"
#include "malum_platform.hpp"
#include "rk3588_env.hpp"
#include "rk3588_hdmi_sound.hpp"
#include "rk3588_i2s_out.hpp"
#include "rk3588_ring_dma.hpp"

namespace malum::hdmi_audio {

namespace {

constexpr uint64_t kCru = 0xfd7c0000u, kI2s = 0xfddf0000u, kHdmi = 0xfde80000u, kDmac = 0xfed10000u,
                   kVo1Grf = 0xfd5a8000u;
constexpr uint32_t kCoreId = 0x48515458u; /* the transmitter's register 0, TRM Part 2, p. 2647 */
constexpr uint32_t kGpllHz = 1188000000u; /* i2s_out::prepare() takes no other */
constexpr uint32_t kBytesPerFrame = 8u;   /* two words of 32 bits */
constexpr uint32_t kFirstMultiple = 64u;  /* where ring_dma::start() may begin */
constexpr uint32_t kUnderrun = 1u << 1;   /* for the engine's list of errors */
constexpr uint32_t kProgramOffset = 0x20000u, kJackProgramOffset = 0x20100u, kInputOffset = 0x40000u,
                   kAreaBytes = 0x60000u; /* behind a stereo ring; and the microphone's */
static_assert(i2s_out::fifo_address == kI2s + 0x24u);

struct rk_state {
    MmioRegion cru, i2s, hdmi, vo1_grf, dmac;
    uintptr_t area = 0u;
    uint64_t area_phys = 0u;
    uintptr_t input = 0u; /* the microphone's ring */
    bool prepared = false, owned = false, quiesced = false;
    bool stuck = false;      /* the DMA channel did not stop: its memory stays its own */
    bool to_monitor = false; /* the present stream */
    uint64_t stream_key = 0u;
    hw_stream_info info = {};
};
rk_state g{};

/* What the monitor takes. The display driver writes it when one comes or goes, the engine's work loop reads it: into the one of
 * the two places that is not in use. */
struct Sink {
    calc::lpcm_caps caps; /* of the jack alone when the monitor takes no sound */
    bool sound;           /* the monitor has some */
    uint64_t key;         /* of its EDID */
    char name[14];
};
Sink g_sinks[2]{};
uint32_t g_sink = 0u;

const Sink &sink() noexcept {
    return g_sinks[__atomic_load_n(&g_sink, __ATOMIC_ACQUIRE)];
}

/* "Basic audio" of CTA-861, which all sinks take that take any, and more exact words: both are in the reach of the jack too. */
void add_basic(calc::lpcm_caps &caps) noexcept {
    calc::add_lpcm(caps, 1u << 3 | 1u, 0x07u, 0x07u);
}

/* Without an EDID the boot-arg malum_hdmi_audio=1 stands for a monitor with speakers. */
void set_sink(bool there, const uint8_t *edid, size_t length) noexcept {
    const uint32_t next = __atomic_load_n(&g_sink, __ATOMIC_RELAXED) ^ 1u;
    Sink &s = g_sinks[next];
    s = {};
    if (there && length != 0u) {
        s.caps = calc::parse_edid_lpcm(edid, length);
        (void)calc::edid_monitor_name(edid, length, s.name, sizeof(s.name));
        s.key = calc::edid_hash(edid, length);
        s.sound = calc::format_rates(s.caps, calc::kPcmFormats[0], calc::kUnprovenWide) != 0u;
    } else {
        s.sound = there;
    }
    s.key |= 1u;
    if (!s.sound || length == 0u) {
        s.caps = {};
        add_basic(s.caps);
    }
    __atomic_store_n(&g_sink, next, __ATOMIC_RELEASE);
    klog("[MALUM-AUDIO] monitor %s: %s\n", there ? s.name[0] ? s.name : "without a name" : "unplugged",
         s.sound ? "takes sound" : "no sound");
}

/* There is a monitor, and it takes sound */
bool monitor_ready() noexcept {
    return g.prepared && sink().sound && display::hdmi::connected();
}

ring_dma::Ring ring() noexcept {
    return {0u,
            i2s_out::dma_request,
            static_cast<uint32_t>(g.area_phys),
            hw_ring_bytes(),
            i2s_out::fifo_address,
            reinterpret_cast<volatile uint8_t *>(g.area + kProgramOffset),
            static_cast<uint32_t>(g.area_phys) + kProgramOffset};
}
bool halt() noexcept {
    KernelEnv env;
    if (ring_dma::stop(g.dmac, ring(), env)) return true;
    if (!g.stuck) klog("[MALUM-AUDIO] the DMA channel does not stop\n");
    g.stuck = true;
    return false;
}

bool prepare_area(uint64_t phys) noexcept {
    if (phys == 0u || (phys & 0xffffu) != 0u || phys + kAreaBytes > 0x100000000ULL) {
        klog("[MALUM-AUDIO] malum_audio_dma=0x%llx is not usable\n", static_cast<unsigned long long>(phys));
        return false;
    }
    g.area = kpi_ml_io_map(phys, kAreaBytes);
    g.area_phys = phys;
    if (!g.area) return false;
    return true;
}

} // namespace

bool enabled() noexcept {
    uint32_t on = 0u;
    return kpi_PE_parse_boot_argn("malum_hdmi_audio", &on, sizeof(on)) && on == 1u;
}

/* display_rk3588.cpp calls these: at the start, when the monitor is unplugged, and when one is plugged in. */
void capture_boot_sink(uint32_t, const uint8_t *edid, size_t length, uint32_t, const char *) noexcept {
    if (enabled()) set_sink(true, edid, length);
}
void invalidate_link(uint32_t) noexcept {
    if (enabled()) set_sink(false, nullptr, 0u);
}
void sink_ready(uint32_t, const uint8_t *edid, size_t length, uint32_t) noexcept {
    if (enabled()) set_sink(true, edid, length);
}

bool hw_prepare() noexcept {
    uint64_t area = 0u;
    (void)kpi_PE_parse_boot_argn("malum_audio_dma", &area, sizeof(area));
    if (!g.cru.map(kCru, 0x1000u) || !g.i2s.map(kI2s, 0x1000u) || !g.hdmi.map(kHdmi, 0x1000u) ||
        !g.vo1_grf.map(kVo1Grf, 0x1000u) || !g.dmac.map(kDmac, 0x1000u))
        return false;
    if (g.hdmi.rd32(0u) != kCoreId || !prepare_area(area)) {
        klog("[MALUM-AUDIO] RK3588: no transmitter or no memory (id 0x%08x)\n", g.hdmi.rd32(0u));
        return false;
    }
    /* Once with all clocks on, so that the I2S controller and the DMA controller may be asked from now on */
    KernelEnv env;
    if (const char *what = i2s_out::prepare(g.cru, g.i2s, 48000u, env)) {
        klog("[MALUM-AUDIO] RK3588: %s\n", what);
        return false;
    }
    (void)i2s_out::stop(g.i2s, env);
    g.info.tmds_hz = display::hdmi::g_pixel_khz * 1000ull;
    g.prepared = true;
    klog("[MALUM-AUDIO] RK3588: I2S5 to HDMI0, ring at 0x%llx\n", static_cast<unsigned long long>(area));
    jack::prepare(kGpllHz);
    return true;
}

bool register_device() noexcept {
    return enabled() && hw_prepare() && engine_register_device("rockchip,rk3588-dw-hdmi-qp");
}

uint32_t hw_max_channels() noexcept {
    return 2u;
}
void hw_set_format(const calc::pcm_format &) noexcept {} /* always 32-bit words */
void *hw_input_ring() noexcept {
    /* Not of g.area, which is mapped as a device's: IOAudioStream clears the buffer it gets with DC ZVA, and that faults
     * there. */
    if (g.prepared && jack::has_microphone() && g.input == 0u) {
        constexpr uint32_t kMapAnywhere = 1u, kMapWriteCombined = 0x400u;
        IOMemoryDescriptor *md = kpi_IOMemoryDescriptor_withPhysicalAddress(
            g.area_phys + kInputOffset, hw_ring_bytes(), kIODirectionInOut);
        IOMemoryMap *map = md ? kpi_IOMemoryDescriptor_map(md, kMapAnywhere | kMapWriteCombined) : nullptr;
        g.input = map ? kpi_IOMemoryMap_getVirtualAddress(map) : 0u;
    }
    return reinterpret_cast<void *>(g.input);
}
uint32_t hw_ring_bytes() noexcept {
    return ring_bytes_for(2u);
}
bool hw_format_fits(uint32_t channels, uint32_t rate_hz) noexcept {
    return channels == 2u && rate_hz <= 48000u;
}
uint32_t hw_unproven() noexcept {
    return calc::kUnprovenWide; /* the words have room for 24 bits */
}

int32_t hw_start_stream(uint32_t rate_hz, resume_frame_fn resume, void *ctx) noexcept {
    const calc::rate_info *rate = calc::find_rate(rate_hz);
    if (!g.prepared || hw_unusable() || !rate || !hw_format_fits(2u, rate_hz) || !hw_link_ready())
        return kOfflineReturn;
    const uint64_t t0 = now_usec();
    if (!halt()) return kOfflineReturn;
    KernelEnv env;
    g.to_monitor = monitor_ready();
    g.stream_key = hw_sink_key();
    const char *what = i2s_out::prepare(g.cru, g.i2s, rate_hz, env);
    if (!what && g.to_monitor) what = hdmi_sound::on(g.hdmi, g.vo1_grf, rate_hz, env);
    if (what) {
        klog("[MALUM-AUDIO] %s\n", what);
        return kOfflineReturn;
    }
    const uint32_t start =
        (resume ? resume(ctx) : 0u) % kRingFrames * kBytesPerFrame / kFirstMultiple * kFirstMultiple;
    const bool going = ring_dma::start(g.dmac, ring(), start, env);
    g.info.kick_time = kpi_mach_absolute_time();
    i2s_out::run(g.i2s);
    g.owned = true;
    g.info.acr_n = rate_hz == 32000u ? 4096u : rate_hz == 44100u ? 6272u : 6144u;
    g.info.start_us = static_cast<uint32_t>(now_usec() - t0);
    if (g.info.start_us > g.info.start_max_us) g.info.start_max_us = g.info.start_us;
    if (!going) {
        klog("[MALUM-AUDIO] the DMA channel does not start\n");
        (void)hw_stop_stream();
        return kOfflineReturn;
    }
    const auto memory = static_cast<uint32_t>(g.area_phys);
    jack::start(rate_hz, memory, hw_ring_bytes(), start, g.area + kJackProgramOffset,
                memory + kJackProgramOffset, memory + kInputOffset);
    return kIOReturnSuccess;
}

int32_t hw_stop_stream() noexcept {
    if (!g.prepared) return kIOReturnSuccess;
    jack::stop();
    if (g.owned) {
        KernelEnv env;
        g.info.acr_cts = hdmi_sound::measured_cts(g.hdmi);
        /* the clock's packets go on, so that the sink does not lose its lock between two sounds */
        if (g.to_monitor) hdmi_sound::mute(g.hdmi);
        (void)i2s_out::stop(g.i2s, env);
        g.owned = false;
    }
    return halt() ? kIOReturnSuccess : kIOReturnIOError;
}

void quiesce() noexcept {
    if (!g.prepared) return;
    __atomic_store_n(&g.quiesced, true, __ATOMIC_RELEASE);
    (void)hw_stop_stream();
}

bool hw_unusable() noexcept {
    return g.stuck || __atomic_load_n(&g.quiesced, __ATOMIC_ACQUIRE);
}
bool hw_link_ready() noexcept {
    return g.prepared && (monitor_ready() || jack::ready());
}
bool hw_stream_link_ok() noexcept { /* the engine asks each 10 ms while it plays */
    jack::tick();
    return hw_link_ready() &&
           hw_sink_key() == g.stream_key; /* else it starts anew, for another set of outputs */
}
uint64_t hw_sink_key() noexcept {
    return monitor_ready() ? sink().key : jack::ready() ? 2u : 0u; /* keys of monitors are odd */
}

uint32_t hw_take_mai_errors() noexcept {
    return g.owned && i2s_out::take_underrun(g.i2s) ? kUnderrun : 0u;
}

hw_stream_info hw_get_stream_info() noexcept {
    hw_stream_info info = g.info;
    if (g.owned) info.acr_cts = hdmi_sound::measured_cts(g.hdmi);
    return info;
}

/* The one thing that this hardware tells and the engine asks for */
bool hw_read_wire_state(hw_wire_state &out) noexcept {
    out = {};
    if (!g.owned) return false;
    out.crp_cfg = g.info.acr_n;
    out.cts = hdmi_sound::measured_cts(g.hdmi);
    return true;
}

bool hw_dma_frame_index(uint32_t &frame, uint64_t &source_addr, uint32_t &len_rem) noexcept {
    uint32_t at = 0u;
    if (!g.owned || !ring_dma::position(g.dmac, ring(), at)) return false;
    source_addr = g.area_phys + at;
    len_rem = hw_ring_bytes() - at;
    frame = at / kBytesPerFrame;
    return true;
}
uint64_t hw_ring_phys() noexcept {
    return g.area_phys;
}
uint32_t hw_probe_floor_bytes() noexcept {
    return 2u * kFirstMultiple;
}

void hw_dump_transport(const char *reason, uint32_t last_frame) noexcept {
    if (!g.prepared) return;
    uint32_t at = 0u;
    const bool runs = ring_dma::position(g.dmac, ring(), at);
    klog("[MALUM-AUDIO] dump (%s): frame %u, the DMA channel %s, at byte 0x%x, cts %u\n", reason, last_frame,
         runs ? "runs" : "does not run", at, hdmi_sound::measured_cts(g.hdmi));
}

volatile uint64_t *hw_ring_base() noexcept {
    return reinterpret_cast<volatile uint64_t *>(g.area);
}
const char *hw_sink_name() noexcept {
    return !sink().sound ? "Headphones" : sink().name[0] ? sink().name : "HDMI";
}
const calc::lpcm_caps &hw_sink_caps() noexcept {
    return sink().caps;
}
uint32_t hw_thr_override() noexcept {
    return 0u;
}
uint32_t hw_thr_default_word(bool) noexcept {
    return 0u;
}

void hw_ring_write_silence(uint32_t first, uint32_t count, uint8_t) noexcept {
    volatile uint64_t *ring = hw_ring_base();
    if (!ring || first >= kRingFrames || count > kRingFrames - first) return;
    for (uint32_t i = 0; i < count; ++i)
        ring[first + i] = 0u;
}

} // namespace malum::hdmi_audio
