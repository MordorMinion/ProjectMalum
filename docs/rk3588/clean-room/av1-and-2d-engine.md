# Task: power, clocks and reset of the RK3588's AV1 decoder and of its 2D engine

For a writer who has not seen the code that this replaces. Read [README.md](README.md) first: it has the rules.

**Written by** Claude (Anthropic), the assistant that wrote the old version and has read Linux's `pm-domains.c`, `clk-rk3588.c` and `rst-rk3588.c`. What is below comes
from the manual, with its page, from measurements on an Orange Pi 5 Plus, marked **[M]**, or is a wish of the software around it, marked **[S]**.
Nothing is here because one of those drivers does it that way. Where the describer knew a fact from somewhere else before it was measured, it says so.

**Why it is rewritten:** the old version has its registers from the manual, but its order of steps from an older file of the same author, and that one had it from GPL drivers.

**The manual**, [R]: Rockchip RK3588 TRM Part 1, V1.0, 9 March 2022. Page numbers are the printed ones.

**Code that may be used:** `rk3588_vdec_power.hpp` and `rk3588_vdec_test.cpp` (with the `rk3588_iommu.hpp` that it includes) are in the folder. A writer without the old code made them from the manual, for the chip's other video
decoder ([video-decoder.md](video-decoder.md)). Include the first one and use its parts where they fit, and take over from the test's models what helps. They are MIT. Where you find
a mistake in them, say so in `QUESTIONS.md`, and do not change them.

## What it is for

The AV1 decoder and the first "RGA3" core, a 2D engine that copies and converts pictures, are parts of their own, each with a power domain and clocks. Before either can work, its domains
have to be on and its clocks have to run. When a job goes wrong the part has to be brought back to a state in which the next one works. Starting jobs is not part of this.

One header file, C++20, no exceptions, no RTTI, no floating point, no dynamic memory, no standard library but `<stdint.h>`. It runs in a kernel.

## `rk3588_picture_power.hpp`

```cpp
namespace malum::av1_power { /* the AV1 decoder */
/* It can be used from now on. Null, or a short text that says what did not happen. May be called when all or some of it is on already. */
template <class Registers, class Env> const char *on(Registers &pmu, Registers &cru, Env &env) noexcept;
/* After a job that did not end, or ended with an error: afterwards nothing of the old job may write to memory any more, the part has lost all its state, and the next job works.
 * The domains around it stay on, and other parts go on working meanwhile. Null, or what did not happen. */
template <class Registers, class Env> const char *restart(Registers &pmu, Registers &cru, Env &env) noexcept;
}
namespace malum::rga_power { /* the 2D engine RGA3_0: the same two functions */ }
```

`Registers`, `Env`, and where `pmu` and `cru` begin are as in `rk3588_vdec_power.hpp`. The parts' own registers are at 0xFDC70000 (AV1, [R] p. 19) and 0xFDB60000 (RGA3_0, p. 19). The functions do not touch them,
and nobody else does before `on()` has returned null.

| What | Where in [R] |
|---|---|
| Which domains there are, what is in them, and which bus unit (BIU) belongs to which. **Look whether each of the two has one** | Table 7-1, pp. 1092-1095 |
| Which one has to be on before which | Tables 7-2 and 7-3, pp. 1268-1269, and the text around them |
| Switching a domain on and off, with the memory repair | Section 7.5.3, pp. 1269-1270 |
| Software's switches for power, and their state | `PMU_PWR_GATE_SFTCON0`, pp. 1194-1196; `PMU_PWR_GATE_STS0`, pp. 1204-1207 |
| The memory repair by hardware, and its state | `PMU_BISR_CON1`, pp. 1238-1240; `PMU_BISR_STS4`, pp. 1264-1266 |
| Requests to a bus unit, its answer, its state | `PMU_BIU_IDLE_SFTCON0`, pp. 1179-1180; `PMU_BIU_IDLE_ACK_STS0`, pp. 1182-1185; `PMU_BIU_IDLE_STS0`, pp. 1185-1187 |
| AV1: clocks, gates, resets | `CRU_CLKSEL_CON163`, p. 108; `CRU_GATE_CON68`, pp. 162-163; `CRU_SOFTRST_CON68`, p. 198 |
| RGA3_0: clocks, gates, resets | `CRU_CLKSEL_CON100`, p. 90; `CRU_GATE_CON45`, pp. 146-147; `CRU_SOFTRST_CON45`, p. 189 |
| What a reset is, and what causes one | pp. 30-31 |

Wishes and measurements:

- **[S]** Switch on only the domains that the part needs. Others that are on stay on, and are not reset
- **[S]** Speeds: AV1's `aclk` at 396 MHz, its `pclk` from the 200 MHz source; RGA3_0's core clock at 750 MHz. That is what the registers have after a reset ([R] pp. 90, 108). **[M]** It has run on the board, with its supplies, since 29 December
- **[M]** The boot loader leaves GPLL at 1188 MHz and CPLL at 1500, read from their registers ([R] pp. 54-57, 359). Known before from U-Boot's clock header (GPL-2.0+). The code does not change or check them
- **[S]** `CRU_CLKSEL_CON100`, `CRU_GATE_CON45` and `CRU_SOFTRST_CON45` have other parts' bits as well (RGA2, IEP, JPEG). Leave those as they are
- **[S]** Other code may change other bits of the same registers at the same time: the other decoder has a job, or a restart of its own, while one of these two restarts. The upper half of these registers says
  which of the lower bits a write changes. Nobody calls two functions for the same part at once
- **[M]** Reading a register of a part whose power, clock or bus is off can stop the processor for good, without a message
- 10 ms is long enough for each thing that is waited for **[S]**
- Both parts have a memory unit of their own, which forgets everything in `restart()`. The caller sets it up again

The manual leaves open whether and when a reset is needed around switching the power. For RGA3_0 there is a second question: how to be sure that nothing of the old job is on its way when it is reset or
loses its power. Decide from what the manual says, and put it into `QUESTIONS.md`, with what a board could show.

## Test that comes with it

`rk3588_picture_test.cpp`, a program for the PC that prints `N checks, 0 failed` and ends with 0 when all is well. With models of the PMU and the CRU, made from the manual and not from the code under test:

- `on()`: from everything off, from everything on, with only the outer domain on; that no domain is switched on before the one that it needs; that no clock, gate, reset or domain outside of the
  part's own is changed, also not in the registers that it shares; each wait that runs out gives a text that names the domain
- `restart()`: that the power does not go before what the manual wants first; that the outer domain stays on; that a restart that failed can be tried again
- Both parts at once with the other decoder: calls in turns leave each other's bits alone

It has to compile without warnings with `clang++ -std=c++20 -Wall -Wextra -Werror`, and the header also with `-ffreestanding -fno-exceptions -fno-rtti -mgeneral-regs-only --target=aarch64-none-elf`.

## What to hand in

`rk3588_picture_power.hpp`, `rk3588_picture_test.cpp`, `PROVENANCE.md` (which pages were used for what, and what else had any influence) and `QUESTIONS.md`.

## What happens then

The describer puts the header behind the two drivers and repeats what the old version has passed on the board: the AV1 films with 8 and 10 bits, with film grain and super-resolution, each picture against
the ones from before; pictures with 10 bits through the 2D engine; damaged films, and a good one after each; and both beside the other decoder.

## Record

| Date | Who | What |
|---|---|---|
| 29 December 2026 | Claude (Anthropic), describer | This task |
| 29 December 2026 | Claude (Anthropic, Claude Opus 5.6), writer: a new session that the owner started, with this task, [START.txt](av1-and-2d-engine/START.txt), the rules, 50 pages of the manual and the other clean-room files | `malum-kext/rk3588_picture_power.hpp`, `tests/rk3588_picture_test.cpp`, [PROVENANCE.md](av1-and-2d-engine/PROVENANCE.md), [QUESTIONS.md](av1-and-2d-engine/QUESTIONS.md). The owner keeps the session's log |
| 29 December 2026 | Describer | Put behind the two drivers, tried on the board, compared. Header and test are as delivered, but for their formatting (clang-format) |

### Tried on the Orange Pi 5 Plus

- AV1 with 8 and 10 bits, film grain and super-resolution; H.264, HEVC and VP9 with 10 bits through the 2D engine: each picture is the same as before, also with four films at once
- 18 damaged films, each beside a good one and with a good one after it: all good ones right. AV1's decoder never reported an error for them, so its `restart()` was not needed
- **Jobs stopped in the middle.** A trial kernel stopped each fifth job of either part after up to 2.6 ms, called `restart()` and did the job again, with four films at once: 24 of 24 films right. A longer run beside the next point: about 3,900 stopped jobs
  of the 2D engine and 650 of the AV1 decoder in 180 films, and no picture wrong but those of the next point
- **Restarts that fail**, three in a row, made to do so: the job is lost, the driver tries again with the next one, and the next film is right. Five such cases
  of the AV1 decoder made the five wrong films in those 180; the 2D engine's pictures were done by the processor instead
- Not tried: a bus unit of the AV1 decoder that does not come to rest, a memory repair that does not end, PD_VDPU off

### Compared with other code

By [compare.py](video-decoder/compare.py): at most 6 symbols in a row are the same as in Linux v6.14 or Rockchip's kernel 6.1 (its `pm_domains.c`, `mpp_av1dec.c` and the driver of the 2D engine are in the comparison now), 14 with
names made equal, no comment. The old version: 11 and 31.

### Answers to QUESTIONS.md

- **Q2, the wait before RGA3_0 loses its power: it is needed.** The same trial with 0 instead of 100 us: first pictures that never ended, then, after about 160 stopped jobs, the whole board stood still. With 100 us
  nothing like that in about 4,400 stopped jobs. That is no proof that 100 us are always enough
- Q1, the resets: not tried without
- Q5, Q6: the clocks are what they are after a reset, nothing changes while they run
- Q7: never seen
- Q10: the drivers keep to it. After a restart that failed no job is started, and the memory of all programs is kept until one succeeds
