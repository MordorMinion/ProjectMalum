#pragma once
/* Clean-room RP1 Synopsys DWC3 / USB 3.0 xHCI Host Controller & Native macOS IOHIDDevice
 * Keyboard/Mouse Driver for Project Malum (Raspberry Pi 5 / BCM2712 + RP1). */

#include <stdint.h>

namespace malum::xhci {

bool register_usb() noexcept;
/* Halt/restart path only: halt both controllers (RS off, wait HCH) and leave them offline. */
void quiesce() noexcept;

/* DWC3 xHCI controllers that the bootloader left running, at these addresses (0: none), with 1:1 DMA.
 * low_dma: 4 MiB of unused RAM below 4 GiB for controllers with 32-bit DMA (0: none). */
bool register_usb_at(uint64_t bar0, uint64_t bar1, uint64_t low_dma) noexcept;

} // namespace malum::xhci
