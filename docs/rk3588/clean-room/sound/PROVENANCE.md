# Where this code comes from

**Written by** Claude (Anthropic), model Opus 5.6, as the writer of RULES.md, on 29 December 2026.

## The writer is not as clean as RULES.md asks

RULES.md wants a writer who has seen no GPL driver for this hardware. **That cannot be claimed here.** The training of this model very likely contained Linux's `rockchip_i2s_tdm.c`, `pl330.c`, `dw-hdmi-qp.c` and
the clock code of the RK3588. In this work neither they nor the old version were opened, searched for or asked for, and the repository was not touched. Whether the training had an influence all the same cannot be
proved from here. The comparison with Linux and the old version (step 4 of RULES.md) has to answer that. The describer is a Claude as well.

## What was noticed as remembered, and not used

- That Linux's driver for this DMA controller has a special case for Rockchip chips and `DMAFLUSHP`. The code uses `DMAFLUSHP`, as the examples of [A] pp. 2-18 and 2-20 do. QUESTIONS.md, 2
- That 64 clocks of SCLK a frame, with an MCLK of 128, is a usual choice. The code has 128 for both, from the measurement in the task and [R1] p. 1548. QUESTIONS.md, 4

## Sources

Only TASK.md, RULES.md, START.txt and the folder `manual/`. [R1], [R2]: Rockchip RK3588 TRM Part 1 and 2, V1.0. [A]: Arm DDI 0424D, revision r1p2, which the owner supplied.

| File | Pages |
|---|---|
| `rk3588_ring_dma.hpp` | [R1] 1314-1320, 1335-1336, 1343-1345, 1361-1370. [A] 2-9 to 2-20, 2-25 to 2-28, 2-36, 2-37, 3-26 to 3-28, chapter 4 |
| `rk3588_i2s_out.hpp` | [R1] 20, 30, 56-57, 101-102, 119, 158-159, 195-196, 359-360, 1315, 1511-1514, 1518-1541, 1547-1549 |
| `rk3588_hdmi_sound.hpp` | [R1] 789, 1547-1548. [R2] 2606-2608, 2625, 2628, 2652-2659, 2676-2680, 2709-2721, 2733-2734, 2752-2756, 2924-2928 |
| `rk3588_sound_test.cpp` | The same. The models have the offsets and codes written out again, and take none from the headers |

From the task: the interfaces, N, GPLL's 1188 MHz, 128 clocks a frame, what the InfoFrame and the channel's status have to say.

## What is from memory

- **CTA-861**, the Audio InfoFrame: which byte has the number of channels, and that all bytes add up to 0. The type, version and length are in the task
- **IEC 60958-3**, the channel's status: which bits mean "no copyright claimed", the rate, the word length and the channel's number, and that a validity bit of 0 means good
- **The Arm architecture**: `dsb sy` before the controller is told to read memory
- The names of the registers in comments are the manual's

The first two are standards and not a driver's work. No page here has them, so they should be compared with the standards.

## What is our own choice

All times (1 ms for the DMA controller, 10, 50 and 64 us, 2 ms), the level of 16 words, the divider of 6, the shape of the DMA program and the order between the three parts.

## Checked

With clang 18.1.3: no warnings with the flags of TASK.md. The headers also for `aarch64-none-elf`, with every function instantiated, with `-O0` and `-O2`. The test: `273 checks, 0 failed`, also with g++ and its address
and undefined-behaviour sanitizers. Errors were put into copies of the headers, one at a time, and the test finds each of them.

## Changed after a run on the board

The describer ran the first version on an Orange Pi 5 Plus on 29 December 2026 and sent BOARD-REPORT.md: results and pages of the manual, no code. It is the only other source.

- `rk3588_hdmi_sound.hpp`: `on` read 0x82C, `AUDIO_INTERFACE_CONTROL0`, before writing it. Its bit is `WO` ([R2] p. 2679), and the board answers the read with a bus error, which stops the machine. Now it is only written
- `rk3588_sound_test.cpp`: the models refuse a read of every register that has a `WO` bit in the pages we have. The test fails with the first version of the header. The one exception is `CRU_GPLL_CON0` and `CON1`: their
  upper halves are `WO`, they have to be read for GPLL's speed, and the board does it without trouble
- All other reads in the three headers were compared with the manuals. None is of a register with a `WO` bit. The other two headers are unchanged
- `QUESTIONS.md`: the board's answers

The rest of the report is about the first version with that one read kept away from the chip. **The version here has not run on a board yet**, and nobody has listened.
