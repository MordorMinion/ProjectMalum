# Where this comes from

Written on 29 December 2026 by Claude (Anthropic, model Claude Opus 5.6) as the writer of RULES.md: `rk3588_picture_power.hpp`, `rk3588_picture_test.cpp`, `QUESTIONS.md` and this file.

## What was read

START.txt, RULES.md, TASK.md, `manual/pages.txt`, the eight pictures of pages, `rk3588_vdec_power.hpp` and `rk3588_vdec_test.cpp`. `rk3588_iommu.hpp` was there and was not needed.
Nothing else: no old code, no repository, no driver, no network, no search. The list of the project's files that came with the job showed the names of files in other folders; none was opened.

| What | Pages |
|---|---|
| Where PMU and CRU begin | 18, 29 |
| What resets a part, and that a reset passes "sync logic" | 30-31, figure 2-2 |
| Dividers and gates in general | 30 |
| RGA3_0: speed, gates, resets | 90; 146-147; 189 |
| AV1: speed, gates, resets | 108; 162-163; 198 |
| Gates of PD_VDPU's bus unit | 146 |
| Which domains there are, and that RGA3_0 has no bus unit | 1091-1097, figure 7-2, table 7-1 |
| Requests to the bus units, answers, states | 1179-1187 |
| Switches and states of the power | 1194-1196, 1204-1207 |
| Memory repair and its state | 1238-1240, 1264-1266 |
| Order of domains; the flows for power | 1268-1270, tables 7-2 and 7-3 |

## What comes from the other clean-room writer's files

- The header includes `rk3588_vdec_power.hpp` and uses its PMU registers, `change`, `until`, `has_power`, `power_up`, `repair_end`, `bus_resume`, the description of PD_VDPU, the 10 us, and the address of
  `CRU_GATE_CON44`. The shape of `on()` and `restart()`, with the way back in after a failed restart, follows that file too. Each step was checked against the manual again.
- The test takes over the shape of the models in `rk3588_vdec_test.cpp`, and the other decoder's bits and values after a reset. That file's page references for those were not checked, as the pages are not all here.

## What else had any influence

The writer's training included drivers for this hardware: Linux's power domains, clocks and resets for Rockchip, drivers for RGA and AV1, parts of U-Boot and of Rockchip's kernel. This was said to the owner
before any code was written. None of it was used on purpose, and no such code was looked at. What was noticed on the way:

- That power domains are switched by "idle request, wait, power" is known to the writer from there as well. The order here is the one on pp. 1269-1270.
- The writer has a general memory that RGA drivers stop the engine through its own registers. The task keeps these functions away from those registers, and nothing of it is in the code. `QUESTIONS.md`, Q2,
  only says that those registers are the next place to look.
- Stopping the core's clock and waiting 100 us before RGA3_0 loses its power is the writer's own idea, from the gates on p. 147. It is not remembered from a driver.

A model cannot prove what its training did to a choice of words. The check for copies in RULES.md is there for that.

## What was run

With Ubuntu clang 18.1.3 on a PC (x86-64), all without warnings:

- `clang++ -std=c++20 -Wall -Wextra -Werror rk3588_picture_test.cpp`, and the program: `41294 checks, 0 failed`. The same with g++ and its checks for addresses and undefined behaviour
- a file that includes the header and calls all four functions, with `-ffreestanding -fno-exceptions -fno-rtti -mgeneral-regs-only --target=aarch64-none-elf` added

To see whether the test notices mistakes, 23 were put into the header, one at a time: steps and waits left out, wrong bits, bits of RGA2 and the JPEG decoder. The test reports a failure for each. One of them (no time
between power and the end of the reset) was missed at first; the test now has a quick memory repair, which shows it.

Nothing has run on a board. The models follow the manual where it speaks. How RGA3_0 behaves without a core clock is made up in the model, so the test shows only that the code does what `QUESTIONS.md` says, not that it is enough.
