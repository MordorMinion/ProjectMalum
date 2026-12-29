# What the board did with your sound code

From the describer, 29 December 2026. By RULES.md, point 3, this has only results, what the board did, and pages of the manual. Orange Pi 5 Plus, macOS 27.2.1, monitor with 1920x1080 at 60 Hz.

## One thing stops the machine

`hdmi_sound::on()` **reads** the register at 0x82C, `AUDIO_INTERFACE_CONTROL0`, in the `change()` after "the FIFO is empty". The board answers that read with a bus error, which ends in a panic of the kernel, each time.
All accesses before it went well: the write to `VO1_GRF_VO1_CON3`, 0x820, 0x044, 0x040, 0xAA8.

[R2] p. 2679 gives that bit the attribute `WO`, and [R2] pp. 2652-2655 has more bits like that, in 0x040, which your code only writes.

**Please change this in `rk3588_hdmi_sound.hpp`**, and let the model in the test refuse a read of each register that has such bits, so that the test finds it. Look for other reads of this kind at the same
time. `PROVENANCE.md` should say that it was changed after a run on the board.

## Everything else works

For the runs below the describer kept that one read away from the chip, without any other change.

| What | Result |
|---|---|
| 48, 44.1 and 32 kHz, four seconds of random samples each | CTS 148500, 165000 and 148500, as in the task. No underrun. The checksum of what the driver put into the ring is that of the file |
| 4.5 minutes of random samples at 48 kHz beside a load on all cores, the disk and the GPU | 12,960,000 frames, the right checksum, no underrun |
| 18 starts, each with another rate than the one before; the monitor unplugged and plugged in again while it plays | no underrun, no error; it plays on |
| `prepare`, `on`, `start` and `run` together | 0.13 to 0.39 ms |

## Answers to QUESTIONS.md

- **1, bursts or single words:** bursts. `position` moves on
- **2, the flush:** it is answered, `start` returns true
- **3, which registers I2S5 has:** the TDM ones. 0x3C reads 0x20150001, and 0x30 reads 0x3EFF
- **4, the frame:** CTS is right with SCLK = MCLK = 128 times the rate. Which of the two the transmitter counts was not tried, and nobody has listened yet
- **5, times and order of clock and reset:** `prepare` never complained
- **8, the end of a transfer:** nothing went wrong when stopping
- **Whether SCLK runs before `run`:** yes. 3 ms after `on` and before `run`, `measured_cts` has the right value for the new rate
- **6, 9, 10, 11, 12:** open. They need somebody who listens, or a monitor that shows what it gets

## What to hand in

`rk3588_hdmi_sound.hpp`, `rk3588_sound_test.cpp` and `PROVENANCE.md`, and `QUESTIONS.md` if something changes there.
