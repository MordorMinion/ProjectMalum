// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* The headphone jack of the Orange Pi 5 Plus: an ES8388 at I2C 7 and I2S 0. It has no sound device of its own but plays the
 * ring of the HDMI sound (hdmi_audio_rk3588.cpp) as well: both clocks come from the GPLL by the same fraction, so that they
 * do not drift apart, and the volume is in the samples already. */
namespace malum::jack {

/* Once, before all others: finds the codec. Does nothing without the boot-arg malum_jack=1. `gpll_hz`: the PLL's rate. */
void prepare(uint32_t gpll_hz) noexcept;
bool ready() noexcept;

/* Boot-arg malum_mic: 1 the microphone on the board, 2 the one of a headset, 0 none (then the converters for it stay off). */
bool has_microphone() noexcept;

/* Plays the ring from byte `start` on, and fills `input`, a ring of the same size, from the same place on: two words of 32
 * bits a frame. `code` (two times 0x100 bytes) is for the DMA's programs. */
void start(uint32_t rate_hz, uint32_t ring, uint32_t ring_bytes, uint32_t start, uintptr_t code,
           uint32_t code_phys, uint32_t input) noexcept;
void stop() noexcept;

/* About each 10 ms while it plays: the amplifier is on while a plug is in. */
void tick() noexcept;

} // namespace malum::jack
