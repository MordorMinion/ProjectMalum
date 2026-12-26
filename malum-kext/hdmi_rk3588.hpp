#pragma once
/* What the RK3588's HDMI transmitter 0 knows of the monitor: whether one is there, its EDID, and the pixel clock. */

#include <stdint.h>

namespace malum::display::hdmi {

inline constexpr uint32_t kEdidBytes = 256u;

/* The transmitter runs already (bootloader). Connects the pins for detection and for the EDID. */
bool start() noexcept;
bool connected() noexcept;
/* How many bytes of the EDID came with right checksums: 0, 128 or 256. Takes about 0.1 s. */
uint32_t read_edid(uint8_t (&edid)[kEdidBytes]) noexcept;
/* As the transmitter counts it, which is right up to 170 MHz and 14 % too little beyond; 0: no picture */
uint32_t counted_khz() noexcept;
/* The mode that is on, from display_rk3588.cpp */
extern uint32_t g_pixel_khz;

/* The refresh rate in mHz. The measurement is a little off: a whole number of pictures a second, or that / 1.001, is meant
 * when it is that close. */
constexpr uint32_t refresh_mhz(uint32_t khz, uint32_t h_total, uint32_t v_total) noexcept {
    if (h_total == 0u || v_total == 0u) return 0u;
    const auto measured = static_cast<uint32_t>(khz * 1000000ULL / (uint64_t{h_total} * v_total));
    const uint32_t whole = (measured + 500u) / 1000u * 1000u;
    const uint32_t meant[] = {whole, (whole * 1000u + 500u) / 1001u};
    for (uint32_t exact : meant)
        if ((measured > exact ? measured - exact : exact - measured) <= exact / 20000u) return exact;
    return measured;
}

} // namespace malum::display::hdmi
