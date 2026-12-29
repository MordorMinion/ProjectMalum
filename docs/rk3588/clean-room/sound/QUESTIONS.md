# What the manuals leave open

What was chosen, why, and what a board could show. The numbers are the Q1 to Q12 in the code. [R1], [R2], [A] as in TASK.md.

**After the run on the board of 29 December 2026** (Orange Pi 5 Plus, BOARD-REPORT.md), 1, 2 and 3 are answered, and 4, 5 and 8 in part. 6, 9, 10, 11 and 12 are open: they need somebody who listens, or a monitor that shows what
it gets. 7 was not mentioned: there was no underrun, so it is not known that one would be seen.

## 1. Does I2S5 ask for bursts or for single words?

[A] pp. 2-15 to 2-19 has two kinds of requests. [R1] p. 1364 shows one request wire and does not say what the controller makes of it.

**Chosen:** `DMAWFP burst`. It ignores requests for single words, so it can never write more than the FIFO has room for.
**On a board:** if the kind is "single", `start` succeeds, but `position` stays at `first` for ever and the channel's state (CSR bits 3:0) is 7, "waiting for peripheral".
**Answer:** bursts. `position` moves on.

## 2. Does the request line answer a flush?

`DMAFLUSHP` makes the controller ignore requests until the peripheral has answered ([A] p. 2-19). [R1] pp. 1366-1367 describes the instruction, but not whether the lines of this chip answer.

**Chosen:** one flush at the start of the program, as in the examples of [A].
**On a board:** without an answer, `start` returns false with the state at 5, "at barrier", or `position` stays at `first`. Then take out the one call of `flush_requests`.
**Answer:** it is answered, `start` returns true.

## 3. Which registers does I2S5 have?

[R1] names I2S5 in two summaries: the simple controllers (p. 1518) and the TDM ones (p. 1525). They differ in LRCK's control, the place of MCLK's divider and 0x30 to 0x3C.

**Chosen:** the TDM ones, since p. 1511 counts I2S5 among those.
**On a board:** offset 0x3C reads 0x20150001 (p. 1541). If 0x30 reads that instead (p. 1525), it is the simple one.
**Answer:** the TDM ones. 0x3C reads 0x20150001, and 0x30 reads 0x3EFF.

## 4. Which clock does the transmitter count, and how many of SCLK make a frame?

The transmitter has an "audclk" ([R2] p. 2924), and no page says where it comes from. [R1] p. 1548 leads only SCLK, LRCK and data there. The task measured 128 clocks a frame.

**Chosen:** SCLK = MCLK = 128 times the rate, so the count is right whichever of the two it is. Half a frame is then 64 bits with 24 of sound. [R1] p. 1512 allows up to 256 bits a frame. That the transmitter takes 64 bits for
half a frame, and that MCLK may be divided by 1, is said nowhere.
**On a board:** CTS as in the task and yet no sound, or `i2s_ws_err_irq` ([R2] p. 2926), points to the length of the frame. Then try 64 clocks of SCLK, with MCLK staying at 128: SCLK's field 63 and `clkdiv` 1. If CTS then
stays right, audclk is MCLK.
**Answer, in part:** CTS is right at all three rates. Which clock is counted was not tried, and whether the transmitter takes 64 bits for half a frame shows only when somebody listens.

## 5. How long does a reset last, and in which order do clock and reset go?

No page says. **Chosen:** reset on, clocks off, set them, clocks on, 10 us, reset off, 10 us.
**On a board:** if it is wrong, `prepare` may say that the logic does not clear.
**Answer:** `prepare` never complained.

Also open here: how fast a clock the fraction may be fed with. The divider stays at its value after reset, 6, which gives 198 MHz.

## 6. Which I2S format does the transmitter expect?

[R2] pp. 2677-2678 and 2926 have no setting for it. **Chosen:** I2S normal, the first in both manuals. **On a board:** left justified data taken as normal is one bit off: random samples come out doubled or halved.

## 7. Does the underrun show without its interrupt being enabled?

[R1] p. 1535 does not say. **Chosen:** it is enabled in I2S5, and nobody enables it in the interrupt controller. If the software around it listens to that interrupt, this has to change.
**On a board, still to do:** stop the DMA channel with `ring_dma::stop` while I2S5 sends, wait 2 ms, and call `take_underrun`. It has to say true. Until then "no underrun" in a long run proves less than it seems to.

## 8. When is a transfer "completed"?

[R1] p. 1549 says that sending may be switched off only then, and names no bit. **Chosen:** no more requests, wait until the FIFO is empty (2 ms at most), 64 us for the last frame, then off. If the FIFO does not run empty it
is switched off all the same. So `stop` plays up to 24 frames more.
**Answer:** nothing went wrong when stopping.

## 9. Which half of byte 2 has the channel's number?

[R2] p. 2756 writes "{Source Number, Channel Number}", which could mean that the channel is in the lower half. IEC 60958 has it in the upper half. **Chosen:** the standard's: 0x10 and 0x20.
**On a board:** only a monitor or an analyser that shows the channel's status can tell.

## 10. When is the reset of the transmitter's sound path over?

[R2] p. 2653: the bit goes back to 0 by itself, but it can only be written. **Chosen:** 50 us. Which clocks it needs is open too, hence I2S5's clock comes first.

## 11. What are the validity and user bits when I2S does not bring them?

[R2] p. 2678 only says that they are "not received". **Chosen:** validity from the register at 0xF24, which is 0 for "good". That register is only in the list (p. 2628), its bits are on no page here. The user bits are left alone.

## 12. Must Audio Metadata be sent?

Step 7 of [R2] p. 2927 switches it on with the others, and p. 2710 has a bit that lets the first samples wait for it. **Chosen:** none is sent, and the samples do not wait. The task asks for the InfoFrame only.
**On a board:** if CTS is right and no samples arrive, set bit 8 of 0xAA8 and bit 10 of 0xA9C.

# The order of the three parts

No page has all three. **Chosen:**

1. `i2s_out::prepare`: the clock runs, the FIFO is empty, requests are allowed
2. `hdmi_sound::on`: the transmitter's reset may need that clock
3. `ring_dma::start`: fills the FIFO
4. `i2s_out::run`: the first word goes. This is step 9 of [R2] p. 2928

To end: `mute`, `i2s_out::stop`, `ring_dma::stop`. Between two sounds everything is done again from 1.

**On a board:** does SCLK run before `run`? **Answer:** yes. 3 ms after `on` and before `run`, `measured_cts` has the right value for the new rate.

# Other things

- **GPLL's power-down bit** is described both ways: p. 57 says 1 is off, pp. 359-360 say 0 is off. The code does not look at it
- **GPLL's spread spectrum** would make the rate inexact. For CPLL its switch is on p. 56, for GPLL that page is not in the folder. The code does not check it
- **GPLL at another speed** is refused, even where a fraction would be exact, such as 1200 MHz: TASK.md wants a text for any speed that is not expected
- **`stop` of I2S5** reads its registers, so it needs the clocks that `prepare` switches on. Its interface has no CRU, so it cannot check that
- **How far ahead the controller reads:** `position` is the place of the next load. The up to 32 words in the FIFO, and up to 16 in the controller, are not heard yet
