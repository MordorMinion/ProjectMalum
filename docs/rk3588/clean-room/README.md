# Clean-room rewrites: how a new session takes one over

ProjectMalum takes only code that is MIT or clean-room ([licensing.md](../licensing.md)). The assistant that wrote this port's drivers has read GPL drivers for
the files listed there. It may describe what the hardware has to do. It may not write the new code. This folder has one task for each rewrite, for somebody
who has not seen that code: a person, or a new AI session.

| Task | Replaces | State |
|---|---|---|
| [video-decoder.md](video-decoder.md) | `rockchip_iommu.hpp`, the format of the entries in `vdec_mmu.hpp`, and power, clocks and reset in `vdec_rk3588.cpp` | **Done**, 29 December 2026: written by a new session, tried on the board, compared |
| [av1-and-2d-engine.md](av1-and-2d-engine.md) | Power, clocks and reset in `av1_rk3588.cpp` and `rga_rk3588.cpp` | **Done**, 29 December 2026: written by a new session, tried on the board, compared |
| The GPU's power and clock | `mali_supply_rk3588.cpp` | kuudori writes a new one for the main project |
| Network (RTL8125B) | `eth_rtl8125.cpp`, `eth_checksum.hpp` | 0x6e3078 has a driver for the same chip for the main project, [#98](https://github.com/Cam396/ProjectMalum/pull/98) |
| HDMI: monitor and EDID, I2C | `hdmi_rk3588.cpp`, `i2c_rk3588.hpp` | kuudori and 0x6e3078 write new ones for the main project |
| [sound.md](sound.md) | HDMI sound in `hdmi_audio_rk3588.cpp` | **Done**, 29 December 2026: written by a new session, tried on the board, compared |
| Headphone jack and microphone | `jack_rk3588.cpp`, `i2s_out_rk3588.hpp`, `pl330_ring.hpp` | Task to be written. Needs the codec's data sheet (ES8388) |
| Power-off, USB-C | `rk806_off.h`, `usb_c_rk3588.cpp` | Task to be written |
| Fan and temperature | `fan_rk3588.*` | 0x6e3078 has announced a new one for the main project |
| Clock chip | `rtc_rk3588.cpp` | kuudori has a new one for the main project |

## Who does what

1. **The describer** has read the GPL driver, or worked on code that comes from one. Writes the task: what the code has to achieve, its interface, which pages of the
   manual describe the hardware, and what was measured on a board. No code from the old version, no order of steps that is not in the manual, no hint where the manual
   says nothing. Where it is silent, the task says so.
2. **The writer** has seen neither the old code nor a GPL driver for this hardware. Works in a folder of its own with only the task, the manual and the helper
   headers that the task names. No network, no repository.
3. **The describer again** builds the result, runs its tests and tries it on a board. Tells the writer only: compiler errors, results of tests, what the
   board did, and sections of the task or the manual. Never how the old code solves it.
4. **The check for copies.** A script and a reader compare the result with Linux and with the old version, and the outcome goes into the task's file.

The old version is not thrown away: the owner keeps it apart from the repository, where no script and no writer finds it.

The owner starts the writer's session, keeps its log, and says in the pull request which tool wrote what.

## Rules for the writer

- Read only what is in your folder. Do not look anything up on the network or elsewhere on the computer, and do not ask for the old code
- Do not write from memory of Linux, U-Boot, Rockchip's kernel or any other driver for this hardware, not even an order of steps, a name or a number.
  If you notice that you know one, use what the manual says, and note it in `PROVENANCE.md`
- Next to each register, bit and step: the page of the manual, as printed at the foot of the page
- Where the manual is unclear, choose what it supports best, say so in the comment and list it in `QUESTIONS.md`. Do not fill the gap from memory
- Your own names. The manual's names of registers are fine in comments
- The files are MIT: `SPDX-License-Identifier: MIT` in the first line
