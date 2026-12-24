#pragma once
/* What Apple's USB stack needs from the board: apple_usb.cpp uses it, apple_usb_rp1.cpp (Pi 5) and apple_usb_rk3588.cpp
 * implement it. Each also has malum_apple_usb_output_host64, which marks the USB drivers' IODMACommands. */

#include <stdint.h>

namespace malum::apple_usb {

enum class Mode { off, msi, poll };

namespace port {

/* Once, before the first controller starts: take the controllers over from the firmware. False: none can be used. */
bool bring_up(Mode mode);
/* Controller `c` may be given to Apple's driver. */
bool online(uint32_t c) noexcept;
uint32_t intid(uint32_t c) noexcept;
/* The interrupt comes as edges instead of a level. */
bool edge(uint32_t c) noexcept;
/* `driver`, an AppleUSBXHCIPCI, is about to start on controller `c`. */
void started(uint32_t c, void *driver) noexcept;
/* A cacheable kernel address of the RAM at `pa`, valid up to the end of its 16 KiB page. 0: there is none. */
uintptr_t cached_address(uint64_t pa) noexcept;

} // namespace port
} // namespace malum::apple_usb
