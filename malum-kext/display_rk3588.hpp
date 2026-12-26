#pragma once
/* RK3588 display: a desktop on the picture that the bootloader put on HDMI. */

#include <stdint.h>

namespace malum::display {

/* Take over the VOP2 at `vop` with its running Esmart0 window. `frames` is the address of 48 MiB of RAM below
 * 4 GiB that nothing else uses, for two frames; 0 keeps drawing into the bootloader's framebuffer. */
bool register_rk3588_display(uint64_t vop, uint64_t frames) noexcept;

} // namespace malum::display
