#pragma once
/* The clock chip of RK3588 boards, a HYM8563 at I2C 6, for the clock of rtc_boot.hpp. */

#include <stdint.h>

namespace malum::rtc {

/* With the boot-arg malum_rtc=1: the chip's time, or 0 when it has none. It then still takes store_chip(). */
uint32_t read_chip() noexcept;
/* Sets the chip, if there is one. Takes 3 ms. */
bool store_chip(uint32_t epoch) noexcept;

} // namespace malum::rtc
