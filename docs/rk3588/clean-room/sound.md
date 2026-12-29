# Task: sound over HDMI on the RK3588

For a writer who has not seen the code that this replaces. Read [README.md](README.md) first: it has the rules.

**Written by** Claude (Anthropic), the assistant that wrote the old version and has read Linux's `rockchip_i2s_tdm.c`, `pl330.c`, `dw-hdmi-qp.c`, `clk-rk3588.c` and `clk-pll.c`. What is below comes
from the manuals, with the page, from measurements on an Orange Pi 5 Plus, marked **[M]**, or is a wish of the software around it, marked **[S]**. Where the describer knew a fact from somewhere else before it
was measured, it says so.

**The manuals:** [R1] and [R2], Rockchip RK3588 TRM Part 1 and Part 2, V1.0, 9 March 2022, page numbers as printed. [A], Arm's CoreLink DMA-330 TRM, DDI 0424: [R1] names the DMA controller's instructions
(pp. 1369-1370) but not their codes, and sends the reader to Arm's manual for them.

## What it is for

A ring in memory holds sound: frames of two words of 32 bits, left and right, the sample in the upper bits. macOS writes ahead of the place that is being played. The DMA controller DMAC2 brings the ring, round and
round, to the FIFO of the sound controller I2S5, and that feeds the HDMI transmitter HDMI TX0, which sends it with the picture. The picture is there already, and its clocks run: somebody else sets that up.

Two channels, 32, 44.1 and 48 kHz. **[S]**

Three header files, C++20, no exceptions, no RTTI, no floating point, no dynamic memory, no standard library but `<stdint.h>`. They run in a kernel. `Registers` has `uint32_t rd32(uint32_t offset)` and
`void wr32(uint32_t offset, uint32_t value)`. `Env` has `template <class F> bool wait(uint32_t us, F done)`, which asks `done()` until it is true or the time is over, and `void delay(uint32_t us)`. Tests bring their own.

## 1. `rk3588_ring_dma.hpp`: a ring that a DMA channel reads for ever

It knows nothing of sound, and has the controller's non-secure registers.

```cpp
namespace malum::ring_dma {
struct Ring {
    uint32_t channel;            /* of the controller, 0 to 7 */
    uint32_t request;            /* the peripheral's request line */
    uint32_t memory, bytes;      /* the ring; `bytes` is a multiple of 64, at most 2 MiB */
    uint32_t fifo;               /* the address that takes the words */
    volatile uint8_t *program;   /* 256 bytes for the channel's program, not cached ... */
    uint32_t program_address;    /* ... and where the controller finds them */
};
/* The channel reads the ring from byte `first` on (a multiple of 64) and does not stop. False: it did not start. The channel has been stopped before. */
template <class Registers, class Env> bool start(Registers &dmac, const Ring &ring, uint32_t first, Env &env) noexcept;
/* Afterwards the channel reads nothing any more. False: it does not stop, and then its memory must not be used for anything else. */
template <class Registers, class Env> bool stop(Registers &dmac, const Ring &ring, Env &env) noexcept;
/* The byte of the ring that it reads next. False: it does not run, or has met a fault. */
template <class Registers> bool position(Registers &dmac, const Ring &ring, uint32_t &byte) noexcept;
}
```

| What | Where |
|---|---|
| What the controller is, its request lines | [R1] pp. 1314-1316 |
| Registers | [R1] section 12.4, pp. 1317-1363 |
| Giving it an instruction by the debug registers, and the first one of a channel | [R1] section 12.6, p. 1364 on |
| Requests of a peripheral, bursts, what a non-secure channel may do | [R1] pp. 1365-1369 |
| The instructions and their codes | [A], the chapter on the instruction set |

- **[S]** No interrupt is used. Nobody writes the program while the channel runs
- **[S]** The gap between the end of the ring and its beginning must be short: the FIFO is all that there is in between
- **[M]** The controller is on the non-secure side after the boot loader

## 2. `rk3588_i2s_out.hpp`: the sound controller and its clock

```cpp
namespace malum::i2s_out {
/* Clock, reset and format of I2S5 for this rate, with requests to the DMA controller. It does not send yet. Null, or what is wrong. */
template <class Registers, class Env> const char *prepare(Registers &cru, Registers &i2s, uint32_t rate_hz, Env &env) noexcept;
template <class Registers> void run(Registers &i2s) noexcept;                    /* it sends from now on */
template <class Registers, class Env> bool stop(Registers &i2s, Env &env) noexcept; /* it sends nothing, and asks for nothing */
template <class Registers> bool take_underrun(Registers &i2s) noexcept;           /* the FIFO was empty since the last call */
constexpr uint32_t fifo_address = /* where the DMA controller puts the words */;
constexpr uint32_t dma_request = /* DMAC2's line for it */;
}
```

| What | Where in [R1] |
|---|---|
| Where I2S5, DMAC2 and the CRU are | pp. 16-20 |
| What I2S5 can do, and which side it has to be | pp. 1511-1512, 1547-1549 |
| How it works; registers | pp. 1513-1517; section 22.4, from p. 1518. Look which summary goes for I2S5 |
| Order of the steps for sending | Section 22.6, pp. 1548-1549 |
| Clocks: source, divider, fraction, choice | `CRU_CLKSEL_CON140` to `142`, pp. 101-102; what a fraction may be: p. 30 and p. 360 |
| Gates | `CRU_GATE_CON62`, pp. 158-159; DMAC2: `CRU_GATE_CON10`, p. 119 |
| Resets | `CRU_SOFTRST_CON62`, pp. 195-196 |
| GPLL's registers and the formula | pp. 56-57, 359 |

- **[S]** The rate has to be exact: the clock is the source times a fraction, with nothing left over. Read GPLL's speed from its registers. With 1188 MHz, all three rates can be made exactly
- **[M]** GPLL runs at 1188 MHz: m 198, p 2, s 1, k 0. Known before from U-Boot's clock header (GPL-2.0+)
- **[S]** `CRU_GATE_CON10` and `CRU_GATE_CON62` have other parts' bits as well. Leave those as they are. The upper half of these registers says which of the lower bits a write changes
- **[S]** I2S5 has power: it is in the domain of the picture, PD_VO1 ([R1] p. 1095)

## 3. `rk3588_hdmi_sound.hpp`: the transmitter's part

```cpp
namespace malum::hdmi_sound {
/* The transmitter takes what I2S5 sends, for this rate and samples of 24 bits, and tells the monitor. The picture goes on undisturbed. Null, or what is wrong.
 * `vo1_grf` begins at 0xFD5A8000. */
template <class Registers, class Env> const char *on(Registers &hdmi, Registers &vo1_grf, uint32_t rate_hz, Env &env) noexcept;
template <class Registers> void mute(Registers &hdmi) noexcept; /* no more samples; the clock's packets go on, so that the monitor need not find it again */
/* The number CTS that the transmitter has worked out from what arrives. It is right only if the sound's clock is. */
template <class Registers> uint32_t measured_cts(Registers &hdmi) noexcept;
}
```

| What | Where |
|---|---|
| The way of the sound through the transmitter | [R2] pp. 2606-2608 |
| All registers, in a list | [R2] section 24.4, from p. 2609 |
| Reset and switching off of single parts | [R2] pp. 2652-2659 |
| The interface for sound | [R2] pp. 2676-2680 |
| Which packets are sent | [R2] pp. 2709-2721 |
| The Audio InfoFrame | [R2] pp. 2733-2734 |
| Samples, N and CTS, the channel's status | [R2] pp. 2752-2756 |
| Notes on use | [R2] section 24.6, pp. 2924-2937 |
| Connecting I2S5 with HDMI TX0 | [R1] pp. 1547-1548; `VO1_GRF_VO1_CON3`, p. 789 |

- **[S]** N is 4096, 6272 and 6144 for 32, 44.1 and 48 kHz: the values that the HDMI standard recommends. CTS is measured by the transmitter
- **[S]** The Audio InfoFrame is that of CTA-861: type 0x84, version 1, length 10; two channels, front left and front right, everything else "see the stream". The channel's status is that of IEC 60958-3 for
  consumers: linear PCM, no copyright claimed, the rate, 24 bits. If you know these two only from memory and not from a page, say so in `PROVENANCE.md`: they are standards and not a driver's work
- **[M]** With a picture of 148.5 MHz the transmitter works out a CTS of 148500 at 48 kHz, 165000 at 44.1 kHz and 148500 at 32 kHz, as the standard's formula has it. So the clock that reaches it is 128 times the rate
- Whether there is a picture, and a monitor that takes sound, the caller knows
- The registers of the packets have bits for the picture's own packets too. Leave those as they are **[S]**

What the manual leaves open is yours to decide; put it into `QUESTIONS.md`, with what a board could show. That goes above all for the order in which the clock, the transmitter, the sound controller and the DMA channel are
started, and for what has to be reset between two sounds.

## Tests that come with it

`rk3588_sound_test.cpp`, a program for the PC that prints `N checks, 0 failed` and ends with 0 when all is well. With models made from the manuals and not from the code under test:

- A small DMA controller that takes the debug registers and runs the channel's program from memory: for rings of several sizes, up to 2 MiB, and several starting points, it reads each word of the ring once a round, in
  order, for three rounds; it waits for the peripheral before each burst; the program fits its 256 bytes; `stop()` in the middle, and `start()` again; a fault; a controller that never becomes idle
- The clock: for each rate the source times the fraction is exact; other parts' bits stay; GPLL at another speed than expected gives a text and no sound
- I2S5: nothing is sent before `run()`; the format is changed only when it is stopped
- The transmitter: the InfoFrame's sum is right; the packets for the picture stay; samples are sent only when the clock's packets are

It has to compile without warnings with `clang++ -std=c++20 -Wall -Wextra -Werror`, and the headers also with `-ffreestanding -fno-exceptions -fno-rtti -mgeneral-regs-only --target=aarch64-none-elf`.

## What to hand in

`rk3588_ring_dma.hpp`, `rk3588_i2s_out.hpp`, `rk3588_hdmi_sound.hpp`, `rk3588_sound_test.cpp`, `PROVENANCE.md` (which pages were used for what, and what else had any influence) and `QUESTIONS.md`.

## What happens then

The describer puts the headers behind the existing sound driver and repeats what the old version has passed on the board: the three rates with the numbers above, 4.5 minutes of random samples beside a load on the
processor, the disk and the GPU without an underrun and with the right checksum, a monitor that is unplugged and plugged in again. **Nobody has listened yet**, with the old version either.

The headphone jack and the microphone use the first two headers with I2S0 and DMAC0, and get a task of their own.

## Record

| Date | Who | What |
|---|---|---|
| 29 December 2026 | Claude (Anthropic), describer | This task |
| 29 December 2026 | Claude (Anthropic, Claude Opus 5.6), writer: a new session that the owner started, with this task, [START.txt](sound/START.txt), the rules, 217 pages of Rockchip's manual and Arm's DDI 0424D | The three headers, `tests/rk3588_sound_test.cpp`, [PROVENANCE.md](sound/PROVENANCE.md), [QUESTIONS.md](sound/QUESTIONS.md). The owner keeps the session's log |
| 29 December 2026 | Describer | Tried on the board. One read of a register that can only be written stopped the kernel: [BOARD-REPORT.md](sound/BOARD-REPORT.md) went to the writer, with results and pages, no code |
| 29 December 2026 | Writer, the same session | That access changed, and a test that finds it |
| 29 December 2026 | Describer | Put behind the sound engine, tried again, compared. Headers and test are as delivered, but for their formatting (clang-format) |

### Tried on the Orange Pi 5 Plus

- 48, 44.1 and 32 kHz: CTS 148500, 165000 and 148500. The checksum of what the driver put into the ring is that of the file
- 4.5 minutes of random samples at 48 kHz beside a load on all cores, the disk and the GPU: 12,960,000 frames, the right checksum, no underrun
- 18 starts, each with another rate than the one before; and the monitor unplugged and plugged in again while it plays (this one with the version before the change)
- **An underrun is noticed** (QUESTIONS.md, 7). A trial kernel stopped the DMA channel in the middle of a sound, three times: 2 ms later `take_underrun()` says true, and only once. The engine goes on by itself
- **Nobody has listened yet.** That everything is right up to the transmitter does not say that a monitor plays it: QUESTIONS.md, 4, 6 and 9 to 12

### Compared with other code

By [compare.py](video-decoder/compare.py), now with Linux's `pl330.c`, `rockchip_i2s_tdm.c` and `.h`, and `dw-hdmi-qp.c` and `.h`: at most 7 symbols in a row are the same as in Linux v6.14 or Rockchip's kernel 6.1, 16 with names made equal,
no comment. The old version: 14, and 51 in lists of constants.

### What the old version did beside this

It read two registers of the transmitter that are not in the manual, the state and the speed of its clocks. They were known only from Linux. Nothing asks for them any more: the display driver knows whether there
is a monitor, and CTS tells whether the clock is right.
