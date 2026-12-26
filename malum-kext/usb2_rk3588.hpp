#pragma once
#include <stdint.h>

namespace malum::usb2 {

/* Offers the USB 2 ports' controllers, which the bootloader left running, to malum_usb2d. `pool`: 8 MiB of RAM below 4 GiB that
 * nothing else uses. */
bool start(uint64_t pool) noexcept;

} // namespace malum::usb2
