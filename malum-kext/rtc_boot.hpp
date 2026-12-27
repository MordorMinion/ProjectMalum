#pragma once
/* The IORTC of RK3588 boards: the clock chip's time at boot, or the boot-arg `malum_epoch=`, plus the uptime. */

#include <stdint.h>

namespace malum::rtc {

/* epoch: seconds since 1970, not later than now, from the loader; 0 for none. */
bool register_boot_clock(uint64_t epoch) noexcept;

} // namespace malum::rtc
