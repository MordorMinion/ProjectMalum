#pragma once
/* Realtek RTL8125 2.5 Gigabit Ethernet on a PCIe link that the bootloader configured (RK3588 boards). */

#include <stdint.h>

namespace malum::rtl8125 {

/* Registers en<unit> for the controller whose 64-bit memory BAR (BAR2) is at `bar`. */
bool register_ethernet_at(uint64_t bar, uint32_t unit) noexcept;

} // namespace malum::rtl8125
