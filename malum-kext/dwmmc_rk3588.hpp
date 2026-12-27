#pragma once
/* The microSD slot of RK3588 boards. */

namespace malum::dwmmc {

/* With the boot-arg malum_sd=1: look for a card, and publish it as a disk. Call it once macOS has its root device: the
 * card's disk gets a number after the SSD's then. Read-only without malum_sd_rw=1. A card put in later is not seen. */
void start() noexcept;

} // namespace malum::dwmmc
