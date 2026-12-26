// SPDX-License-Identifier: MIT
/* The hardware side of hdmi_audio_engine.cpp for the RK3588: DMAC2 (PL330) feeds I2S5 from a ring in memory, and
 * I2S5 feeds the HDMI0 transmitter, which the bootloader has set up together with the picture. It implements the functions
 * of hdmi_audio_internal.hpp that hdmi_audio_hw.cpp has for the Raspberry Pi 5 (build_malum_kext.py takes one or the
 * other), so its names fit the Pi's hardware better.
 *
 * Register addresses, bits and the order of the steps come from Linux v6.18 (rockchip_i2s_tdm.h, clk-rk3588.c,
 * dw-hdmi-qp.h, pl330.c) and the PL330's manual. Unlike the Pi's part this was not made by a clean-room process.
 *
 * The transmitter measures what arrives, so the path can be checked without ears: its audio clock in kHz (128 times
 * the sample rate) and the CTS value that it works out for the sink, 148500 for 48 kHz with 1920x1080 at 60 Hz. */

#include "hdmi_audio_bcm2712.hpp"
#include "hdmi_audio_internal.hpp"
#include "hdmi_rk3588.hpp"
#include "i2s_out_rk3588.hpp"
#include "jack_rk3588.hpp"

namespace malum::hdmi_audio {

namespace {

using namespace i2s_out;

constexpr uint64_t kCru = 0xfd7c0000u, kI2s = 0xfddf0000u, kHdmi = 0xfde80000u, kDmac = 0xfed10000u;
constexpr uint32_t kMclkPerFrame = 128u;

/* CRU: writes take a mask of the bits to change in the upper half */
constexpr uint32_t kGpllCon = 0x1c0u; /* M, then P and S, then K */
constexpr uint32_t kClkSrc = 0x530u, kClkFrac = 0x534u, kClkMux = 0x538u;
constexpr uint32_t kGateDmac = 0x828u, kGateI2s = 0x8f8u, kResetI2s = 0xaf8u;
constexpr uint32_t kGateI2sBits = 1u << 6 | 1u << 7 | 1u << 8 | 1u << 12, kResetI2sBits = 1u << 8 | 1u << 12;

/* HDMI transmitter (Synopsys "QP") */
constexpr uint32_t kSwReset = 0x40u, kSwDisable = 0x44u, kSwAudio = 1u << 10;
constexpr uint32_t kClockStatus = 0xb0u, kAudioClockKhz = 0xc0u;
constexpr uint32_t kAudioIf = 0x820u, kAudioIfControl = 0x82cu, kAudioIfI2s = 1u | 1u << 2 | 1u << 4;
constexpr uint32_t kPacketEnable = 0xaa8u, kPacketAcr = 1u << 1, kPacketSamples = 1u << 2,
                   kPacketInfoframe = 1u << 15;
constexpr uint32_t kInfoframe = 0xc20u, kAudioPacketControl = 0xe20u, kAcrN = 0xe40u, kAcrControl = 0xe44u;
constexpr uint32_t kAcrCts = 0xe4cu, kChannelStatus0 = 0xe60u, kChannelStatus1 = 0xe64u;
constexpr uint32_t kOverrideStatus = 1u << 12 | 1u << 0; /* parity and channel status from here */

/* DMAC2 */
constexpr uint32_t kDmaRequest = 2u; /* request line of I2S5's transmitter */
constexpr uint32_t kProgramOffset = 0x20000u, kJackProgramOffset = 0x20100u, kInputOffset = 0x40000u,
                   kAreaBytes = 0x60000u; /* behind a stereo ring; and the microphone's */

struct rk_state {
    MmioRegion cru, i2s, hdmi;
    DmaChannel dma;
    uintptr_t area = 0u;
    uint64_t area_phys = 0u;
    uintptr_t input = 0u; /* the microphone's ring */
    uint32_t gpll_hz = 0u;
    bool prepared = false, owned = false, quiesced = false;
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

/* The monitor takes sound, and the picture's three clocks are on */
bool monitor_ready() noexcept {
    return g.prepared && sink().sound && (g.hdmi.rd32(kClockStatus) & 0x3fu) == 0x15u;
}

void cru_set(uint32_t reg, uint32_t mask, uint32_t value) noexcept {
    g.cru.wr32(reg, mask << 16 | value);
}

/* The clock is GPLL * m / n; the divider wants n at least 20 times m, which every rate here has by far. */
bool set_clock(uint32_t rate_hz) noexcept {
    uint32_t m = 0u, n = 0u;
    if (!pl330::fraction(rate_hz * kMclkPerFrame, g.gpll_hz, m, n)) return false;
    cru_set(kGateI2s, kGateI2sBits, 0u);
    cru_set(kClkSrc, 1u << 10 | 0x1fu << 5, 0u); /* from the GPLL, undivided */
    g.cru.wr32(kClkFrac, m << 16 | n);
    cru_set(kClkMux, 3u, 1u); /* use the fraction */
    return true;
}

void set_transmitter(uint32_t rate_hz, const calc::rate_info &rate) noexcept {
    const uint32_t others = g.hdmi.rd32(kPacketEnable) & ~(kPacketAcr | kPacketSamples | kPacketInfoframe);
    g.hdmi.wr32(kSwReset, kSwAudio);
    g.hdmi.wr32(kPacketEnable, others);
    g.hdmi.wr32(kAudioIfControl, 1u); /* empty the FIFO */
    g.hdmi.wr32(kAudioIf, kAudioIfI2s);
    g.info.acr_n = rate_hz == 32000u ? 4096u : rate_hz == 44100u ? 6272u : 6144u;
    g.hdmi.wr32(kAcrN, g.info.acr_n);
    g.hdmi.wr32(kAcrControl, 0u); /* CTS as measured */
    const auto status = [&](uint32_t byte) noexcept {
        return static_cast<uint32_t>(calc::channel_status_byte(byte * 8u, rate.iec_fs_code, 24u));
    };
    g.hdmi.wr32(kChannelStatus0, status(0u) | status(1u) << 8);
    g.hdmi.wr32(kChannelStatus1, status(3u) | status(4u) << 8);
    g.hdmi.wr32(kAudioPacketControl, g.hdmi.rd32(kAudioPacketControl) | kOverrideStatus);
    uint8_t f[14];
    calc::audio_infoframe_bytes(f);
    g.hdmi.wr32(kInfoframe, static_cast<uint32_t>(f[1]) << 8 | static_cast<uint32_t>(f[2]) << 16);
    g.hdmi.wr32(kInfoframe + 4u, f[3] | static_cast<uint32_t>(f[4]) << 8 | static_cast<uint32_t>(f[5]) << 16 |
                                     static_cast<uint32_t>(f[6]) << 24);
    g.hdmi.wr32(kInfoframe + 8u, f[7] | static_cast<uint32_t>(f[8]) << 8);
    g.hdmi.wr32(kSwDisable, g.hdmi.rd32(kSwDisable) & ~kSwAudio);
    g.hdmi.wr32(kPacketEnable, others | kPacketAcr | kPacketInfoframe);
    g.hdmi.wr32(kPacketEnable, others | kPacketAcr | kPacketInfoframe | kPacketSamples);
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
        !g.dma.regs.map(kDmac, 0x1000u))
        return false;
    g.gpll_hz =
        pl330::rockchip_pll_hz(g.cru.rd32(kGpllCon), g.cru.rd32(kGpllCon + 4u), g.cru.rd32(kGpllCon + 8u));
    cru_set(kGateDmac, 1u << 7, 0u);
    cru_set(kGateI2s, kGateI2sBits, 0u);
    if (g.hdmi.rd32(0u) != 0x48515458u || g.gpll_hz == 0u || !prepare_area(area)) {
        klog("[MALUM-AUDIO] RK3588: no transmitter, clock or memory (id 0x%08x, GPLL %u Hz)\n",
             g.hdmi.rd32(0u), g.gpll_hz);
        return false;
    }
    g.info.tmds_hz = display::hdmi::g_pixel_khz * 1000ull;
    g.dma.request = kDmaRequest;
    g.prepared = true;
    klog("[MALUM-AUDIO] RK3588: I2S5 to HDMI0, GPLL %u Hz, ring at 0x%llx\n", g.gpll_hz,
         static_cast<unsigned long long>(area));
    jack::prepare(g.gpll_hz);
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
    if (!g.dma.halt() || !set_clock(rate_hz)) return kOfflineReturn;
    cru_set(kResetI2s, kResetI2sBits, kResetI2sBits);
    kpi_IODelay(5u);
    cru_set(kResetI2s, kResetI2sBits, 0u);
    kpi_IODelay(5u);
    set_format(g.i2s, kMclkPerFrame);
    g.to_monitor = monitor_ready();
    g.stream_key = hw_sink_key();
    if (g.to_monitor) set_transmitter(rate_hz, *rate);
    g.i2s.wr32(kDmacr, kTxWatermark | kTxDma);
    const uint32_t start = (resume ? resume(ctx) : 0u) % kRingFrames * kBytesPerFrame;
    const auto ring = static_cast<uint32_t>(g.area_phys);
    const bool going = g.dma.start(ring, hw_ring_bytes(), start, static_cast<uint32_t>(kI2s) + kTxdr,
                                   g.area + kProgramOffset, ring + kProgramOffset);
    g.info.kick_time = kpi_mach_absolute_time();
    g.i2s.wr32(kXfer, 1u);
    g.owned = true;
    g.info.start_us = static_cast<uint32_t>(now_usec() - t0);
    if (g.info.start_us > g.info.start_max_us) g.info.start_max_us = g.info.start_us;
    if (!going) {
        (void)hw_stop_stream();
        return kOfflineReturn;
    }
    jack::start(rate_hz, ring, hw_ring_bytes(), start, g.area + kJackProgramOffset, ring + kJackProgramOffset,
                ring + kInputOffset);
    return kIOReturnSuccess;
}

int32_t hw_stop_stream() noexcept {
    if (!g.prepared) return kIOReturnSuccess;
    jack::stop();
    const bool stopped = g.dma.halt();
    if (g.owned) {
        g.info.acr_cts = g.hdmi.rd32(kAcrCts) & 0xfffffu;
        g.i2s.wr32(kDmacr, kTxWatermark);
        g.i2s.wr32(kXfer, 0u);
        /* the clock and its packets stay on, so that the sink does not lose its lock between two sounds */
        if (g.to_monitor) g.hdmi.wr32(kPacketEnable, g.hdmi.rd32(kPacketEnable) & ~kPacketSamples);
        g.owned = false;
    }
    return stopped ? kIOReturnSuccess : kIOReturnIOError;
}

void quiesce() noexcept {
    if (!g.prepared) return;
    __atomic_store_n(&g.quiesced, true, __ATOMIC_RELEASE);
    (void)hw_stop_stream();
}

bool hw_unusable() noexcept {
    return g.dma.stuck || __atomic_load_n(&g.quiesced, __ATOMIC_ACQUIRE);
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
    return g.owned && take_underrun(g.i2s) ? kUnderrun : 0u;
}

hw_stream_info hw_get_stream_info() noexcept {
    hw_stream_info info = g.info;
    if (g.owned) info.acr_cts = g.hdmi.rd32(kAcrCts) & 0xfffffu;
    return info;
}

/* The nearest things that this hardware has: mai_smp is the audio clock in kHz as the transmitter measures it, mai_thr
 * the words waiting in the I2S FIFO, crp_cfg the ACR's N. */
bool hw_read_wire_state(hw_wire_state &out) noexcept {
    out = {};
    if (!g.owned) return false;
    out.mai_ctl = g.i2s.rd32(kTxcr);
    out.mai_fmt = g.i2s.rd32(kCkr);
    out.mai_smp = g.hdmi.rd32(kAudioClockKhz);
    out.mai_thr = g.i2s.rd32(kFifoLevel) & 0x3fu;
    out.mai_config = g.hdmi.rd32(kAudioIf);
    out.packet_config = g.hdmi.rd32(kPacketEnable);
    out.crp_cfg = g.hdmi.rd32(kAcrN);
    out.cts = g.hdmi.rd32(kAcrCts) & 0xfffffu;
    out.ram_config = g.cru.rd32(kClkFrac);
    out.ram_status = g.i2s.rd32(kIntsr);
    return true;
}

bool hw_dma_frame_index(uint32_t &frame, uint64_t &source_addr, uint32_t &len_rem) noexcept {
    if (!g.owned) return false;
    const uint32_t status = g.dma.status();
    if (status == pl330::kStopped || status >= pl330::kFaultCompleting) return false;
    source_addr = g.dma.source();
    const uint64_t at = source_addr - g.area_phys;
    if (at > hw_ring_bytes()) return false;
    len_rem = hw_ring_bytes() - static_cast<uint32_t>(at);
    frame = static_cast<uint32_t>(at / 8u) % kRingFrames; /* the end is the beginning */
    return true;
}
uint64_t hw_ring_phys() noexcept {
    return g.area_phys;
}
uint32_t hw_probe_floor_bytes() noexcept {
    return 2u * pl330::kBurstBytes;
}

void hw_dump_transport(const char *reason, uint32_t last_frame) noexcept {
    if (!g.prepared) return;
    klog("[MALUM-AUDIO] dump (%s): frame %u, DMA status 0x%x pc 0x%x fault 0x%x source 0x%x, I2S fifo %u "
         "status 0x%x, "
         "HDMI clocks 0x%x audio %u kHz cts %u\n",
         reason, last_frame, g.dma.status(), g.dma.regs.rd32(pl330::channel_pc(0u)),
         g.dma.regs.rd32(pl330::channel_fault(0u)), g.dma.source(), g.i2s.rd32(kFifoLevel) & 0x3fu,
         g.i2s.rd32(kIntsr), g.hdmi.rd32(kClockStatus), g.hdmi.rd32(kAudioClockKhz),
         g.hdmi.rd32(kAcrCts) & 0xfffffu);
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
    return kTxWatermark;
}

void hw_ring_write_silence(uint32_t first, uint32_t count, uint8_t) noexcept {
    volatile uint64_t *ring = hw_ring_base();
    if (!ring || first >= kRingFrames || count > kRingFrames - first) return;
    for (uint32_t i = 0; i < count; ++i)
        ring[first + i] = 0u;
}

} // namespace malum::hdmi_audio
