#pragma once
/* A software IORTC for boards without an RTC driver: the boot-arg `malum_epoch=` plus the uptime. */

#include <stdint.h>

namespace ravyn::rtc {

/* epoch: seconds since 1970 at about the time of boot, from the loader. */
bool register_boot_clock(uint64_t epoch) noexcept;

} // namespace ravyn::rtc
