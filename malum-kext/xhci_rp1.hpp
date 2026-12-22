#pragma once
/* Clean-room RP1 Synopsys DWC3 / USB 3.0 xHCI Host Controller & Native macOS IOHIDDevice
 * Keyboard/Mouse Driver for Project Malum (Raspberry Pi 5 / BCM2712 + RP1). */

#include <stdint.h>

namespace ravyn::xhci {

bool register_usb() noexcept;

/* DWC3 xHCI controllers that the bootloader left running, at these addresses (0: none), with 1:1 DMA. */
bool register_usb_at(uint64_t bar0, uint64_t bar1) noexcept;

}  // namespace ravyn::xhci
