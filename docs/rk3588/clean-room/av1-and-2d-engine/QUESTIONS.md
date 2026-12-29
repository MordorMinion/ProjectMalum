# Where the manual says nothing, or not enough

What the code does in each case, why, and what a board could show. "p." is a page of the manual.

## The two questions of the task

**Q1. Is a reset needed around switching the power, and when?** The manual does not say. Section 7.5.3 (pp. 1269-1270) has no reset in any of its flows. Figure 2-2 and the
list below it (p. 31) name everything that resets a part, and power that comes back to a domain is not among them.
*Chosen:* all resets of the part (AV1: p. 198, bits 1, 2, 4, 5; RGA3_0: p. 189, bits 10 to 12) are asked for while its domain has no power, held until the power and the repair are
there and 10 us longer, and let go before the bus unit is asked to resume. Nothing is reset *before* the power goes: the manual has no such step, and a bus unit in reset may not answer.
*A board could show:* whether the part's registers have their values from the manual after `restart()` with this step left out. If they do, the power alone resets it.

**Q2. RGA3_0 has no bus unit. How can one be sure that nothing of the old job is on its way when the power goes?** From these pages, one cannot. Table 7-1 (p. 1094) has only RGA3_0 in
PD_RGA30, the list on p. 1091 and the registers on pp. 1179-1187 have no BIU_RGA30, and 7.5.3 says "If BIU interface does not exist, skip this step": the manual lets the power go at once.
*Chosen:* the clock of the core (`clk_rga3_0_core`, p. 147, bit 12) is stopped, the clocks of its bus side are left running, 100 us go by, then the power goes.
Two things in this are guesses: that a core without a clock begins nothing new on the bus, and that the bus side can end what has begun without the core. A write whose data is still in the core may not end.
The 100 us are my number.
*Not chosen:* asking BIU_VDPU to rest. It would be the only answer from hardware, but it belongs to the outer domain, and the other decoder, AV1, RGA2 and the JPEG units need that domain at work.
*Not chosen:* resetting the part first. That breaks off what is on the bus as the loss of power does, and the manual asks for neither.
*A board could show:* `restart()` many times in the middle of large RGA3_0 jobs, with the other decoder and AV1 at work: does either stop, and does anything write to the old target
afterwards (fill it with a pattern after `restart()` and look again later)? The same with the drain left out shows whether it does anything.
If it does go wrong, the part's own registers are the next place to look for a way to stop it; those pages are not in the folder, and the task keeps these functions away from them.

## Other points

**Q3. No number for how long a reset has to last.** 10 us before and after, as in `rk3588_vdec_power.hpp`. The clocks run meanwhile, because the reset passes "sync logic" (figure 2-2, p. 31).

**Q4. PD_VDPU's own bus unit is not reset when this code switches PD_VDPU on.** By the argument of Q1 it might need one (p. 189 has its bits, 4 to 6 of the register before `CRU_SOFTRST_CON45`). It is left out
because other code may be starting at the same time in that domain, because the page with the register's address is not in the folder, and because the other decoder's header does not do it either.
*A board could show:* PD_VDPU off and on again, without a reset, and then a job.

**Q5. PD_VDPU's clocks.** P. 1269 wants the clock of the outer domain's bus unit to be active. So the six gates of that bus unit and its roots (p. 146) are opened if they are closed, and never closed. They
are not in the task's table. The register's address, 0x08B0, is from `rk3588_vdec_power.hpp`, as p. 145 is not in the folder.
Their *speed* (p. 89, not in the folder either) is left as it is: the other decoder's header sets it, and it is not these parts' own.
`aclk_rga3_0` and `hclk_rga3_0` have a gate, but no source or divider in the pages I have. By their names they come from PD_VDPU's roots, and then the speed of RGA3_0's bus is that of PD_VDPU.

**Q6. Changing a clock's source while it runs.** P. 30 calls the dividers free of glitches, and says nothing of that kind about the multiplexers. `on()` writes a speed only if it differs from what is there.
After a reset it does not differ. If something else had chosen another source and the part had power, the change would happen with the clock running.

**Q7. An AV1 job whose bus unit never becomes idle** makes `restart()` fail each time, with "PD_AV1: the bus unit did not become idle". The manual has no way to go on without the answer (p. 1269, flow 1, step 2),
so the power is not taken away by force. *A board could show* whether this ever happens with damaged films.

**Q8. A domain that was switched on by someone else without repair** (p. 1269, flow 2) has no repair to wait for. As in the other header, the repair is waited for only if its bit in `PMU_BISR_CON1` is set.

**Q9. Memory power** (7.5.4, p. 1270) can be switched off apart from the domain's. Those registers are not in the folder. The code takes it that nobody has done so.

**Q10. After a `restart()` that failed, `on()` must not be called**, only `restart()` again: `on()` lets the bus unit or the core's clock go again, and so the old job. The other decoder's header has the same rule.

## About the manual

- Section 7.5.3 speaks of `PMU_IDLE_SFTCON0`, `PMU_IDLE_ACK_STS0` and `PMU_IDLE_STS0`; the registers on pp. 1179-1187 are called `PMU_BIU_IDLE_...`. Taken to be the same.
- Flow 2, step 4 (p. 1269) says to wait until the bus unit is *in* idle state after power up. Flow 3, step 5 (p. 1270) says *exit*. Only flow 3 is used here.

## About the files that were given

`rk3588_vdec_power.hpp` was used as it is and not changed. No mistake was found in the parts used here. Two remarks:

- Its `restart()` asks the bus unit to rest without looking whether the clocks run. If somebody has stopped them, the bus unit may not answer. The new header opens them first.
- Its `on()` and `restart()` write the source and divider of `aclk_vdpu_root` if they differ from its own. Now that AV1 and RGA3_0 may be at work in PD_VDPU at that moment, Q6 applies to them. With the value
  that its test gives for after a reset, nothing is written.
