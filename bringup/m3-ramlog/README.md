# M3 without a serial console: the RAM log card

XNU never returns to U-Boot, so the M1 trick (save the report after the program exits) does not work for
the kernel. Instead the console is copied into RAM, and U-Boot saves it after the board resets.

## Pieces

| Piece | What it does |
| --- | --- |
| `console_16550.patch_image_ring` | Rewrites the kernel's 30-instruction console block. The five entry points stay at their offsets; transmit writes THR, then appends the byte to a 1 MiB ring and cleans its cache line to DRAM (`dc cvac`). Init's entry is the mirror, so each init call adds one stray byte (`w0`, usually NUL) |
| `malum_el2.c`, `MALUM_RAMLOG_PA` | The stub appends what it prints to the same ring (MMU off, with `dc civac` around each access) |
| `malum_el2.c`, `MALUM_WDT_BASE` | Traps WFI and feeds the RK3588 watchdog (`WDT_NS`, `0xfeaf0000`) on every trap until `MALUM_WDT_DEADLINE_S` (`--wdt-deadline`, 150 s) |
| `malum_el2.c`, `MALUM_EL2_HEARTBEAT_S` | Every 10 s (`--heartbeat`), on a trap, prints `[EL2 HB]` lines: trap and WFI counts, the last WFI's PC, `ISR_EL1`, both EL1 timers, the ICC registers, the boot core's GICR frame (`WAKER`, PPI group, enable, pending, active) and `GICD_CTLR`. Shows what an idle kernel waits on |
| `malum_el2.c`, `MALUM_EL2_MONITOR_PA` | Monitor core: the stub starts A55 core 1 (`CPU_ON 0x100`) at EL2 before entering the kernel. Every 2 s it appends a line to its own log at `0x482e0000` (124 KiB): the stub's trap counters, the last trap's ESR and PC, core 0's GICR frame (`WAKER`, enable, pending, active, PPI 27 priority) and pending SPIs. From 30 s on it adds 64 samples of core 0's PC from its CoreSight PMU block (`PMPCSR`, `0xfd10c200`; addresses from Rockchip's BSP device tree), after printing the debug ID registers. A fault in those reads is logged, and sampling continues without them. `--no-monitor` leaves it out |
| `pack_rk3588.py --ramlog` | Builds all of the above. The ring payload goes between boot_args and `RD_PA`: header page at `0x482ff000` (magic, u32 write index in its last word) and text at `0x48300000`. It lies inside `topOfKernelData`, so XNU maps it (VA = PA − `PHYS_BASE` + `VIRT_BASE`) and never allocates it. Stage 1 zeroes it at every boot |
| `m3_card.py` | Builds the card: U-Boot, `boot.scr`, the packed image |

## The card

```bash
python3 boards/rk3588-common/pack_rk3588.py --ramlog --out build/rk3588/malum-rk3588-ramlog.img
python3 bringup/m3-ramlog/m3_card.py --image build/rk3588/malum-rk3588-ramlog.img \
    --u-boot <path>/u-boot-rockchip.bin        # build/rk3588/m3-sdcard-rk3588.img, 272 MiB
```

U-Boot as for the M1 card (`bringup/hello-el2/README.md`), plus `CONFIG_CMD_SETEXPR=y` and
`CONFIG_DISPLAY_CPUINFO=y` (for the `reset_reason` variable). `boot.scr` has three passes:

1. **No m3 files:** fill a 64 KiB canary at `0x482c0000` with `0x5a5aa5a5`, load the image, arm the
   watchdog (TOP 15: 2³¹ cycles of 24 MHz, about 89 s), save the environment as `m3-started.txt` (with
   two watchdog counter readings), then `booti`.
2. **After the reset:** save the header and ring as `m3-ramlog.bin`, the monitor's log as `m3-monitor.bin`
   (`m3_card.decode_monitor()`), and save `m3-result.txt`: the
   canary check (`m3_canary=intact|changed`), `reset_reason` (expect `WDOG`), the raw `CRU_GLB_RST_ST`
   and the ring index.
3. **`m3-ramlog.bin` present:** nothing. Delete the m3 files to run again.

The board resets about 89 s after the kernel stops trapping to the stub (a hang with interrupts
masked, or an EL2 fault), and at most about 150 + 89 s after the stub starts. Turning the power off and
on also runs pass 2, but a cold start most likely loses RAM.

`m3_card.decode_ramlog()` turns `m3-ramlog.bin` back into text.

## The card for a serial console

`--serial` builds a card that boots straight to the shell every time, with no watchdog reset and nothing
written to the card:

```bash
python3 boards/rk3588-common/pack_rk3588.py --ramlog --with-ramdisk --a76 --wdt-deadline 0 --heartbeat 0 \
    --out build/rk3588/m5-serial/malum-rk3588-a76.img
python3 bringup/m3-ramlog/m3_card.py --serial --image build/rk3588/m5-serial/malum-rk3588-a76.img \
    --u-boot <path>/u-boot-rockchip.bin --out build/rk3588/m5-serial/malum-serial-sdcard-rk3588.img
```

The image keeps the RAM log and the monitor core, so after a hang and a reset (not a power cycle) both logs
can still be read from U-Boot's prompt. UART2 runs at 1,500,000 baud, 8N1, without flow control.

## RAM across the reset

DRAM keeps its contents through the watchdog reset on the Orange Pi 5 Plus (first run: `m3_canary=intact`),
although TF-A routes the watchdog to a first global reset and to the PMIC reset output and the DDR init blob
runs again. `CRU_GLB_RST_ST` read 0 and U-Boot did not set `reset_reason` on that run.

## First board run (2026-12-21)

RAM survived the watchdog reset (`m3_canary=intact`), and the log shows the kernel reaching `bsd_init`
(`docs/rk3588/evidence/m3-2026-12-21-orangepi5plus.log`). It stops after `using 3413 buffer headers`,
where QEMU goes straight on to AMFI's developer-mode line: no panic, no EL2 fault. The heartbeat was
added after this run to tell an idle wait (WFI traps continue; look at the timer and GIC state) from a
spin (no traps: the heartbeat stops and the board resets about 89 s later).

The second run (heartbeat card) gave the same 14,308 bytes and no `[EL2 HB]` line at all: after the first
10 s the kernel never trapped to the stub again. It is not idle (an idle kernel traps on WFI), so it is
running or stuck at EL1 where the stub cannot see it. The monitor core was added to sample its PC.

The third run (monitor card) found it: an interrupt storm on the virtual timer. PPI 27 is pending in
every sample, every PC sample is in the IRQ path, and there were only 10 EL2 traps in total. The kernel
expects the timer as an FIQ (`AppleARMGICv3::initBankedInterface` puts PPIs 25..30 in Group 0), but with
TF-A the GIC runs with security enabled, so that write is ignored and the timer arrives as an IRQ that
`AppleARMGIC::handleInterrupt` only EOIs. `boards/rk3588-common/gicv3_timer_irq.py` services it there;
`rk3588_profile_qemu.py --secure-gic` reproduces the board's GIC in QEMU and reaches the shell with it.

The fourth run (`gicv3_timer_irq` and the ramdisk; `pack_rk3588.py --ramlog --with-ramdisk --wdt-deadline 240`)
reached the single-user shell on the board 90–100 s after the stub started: M4
(`docs/rk3588/evidence/m4-2026-12-21-orangepi5plus.log`). The card for that run is 528 MiB.

M5 card (`pack_rk3588.py --ramlog --with-ramdisk --a76 --wdt-deadline 240`, 528 MiB): the stub prints
`[EL2] kernel boot CPU 0x4 (mpidr 0x400): PSCI CPU_ON` and hands off to the first A76, which enters the
kernel as CPU 4; the kernel starts CPUs 5..7 (`[EL2 SMP] PSCI_CPU_ON` and `Secondary CPU online` lines).
The boot A55 then runs the monitor, which watches CPU 4: its redistributor frame (`aff=` should read
`0x400`) and its CoreSight blocks at `0xfd124000`/`0xfd12c000`. With four kernel CPUs, an EL2 print on one
CPU (a trap) can overlap a kernel console print on another; their characters then interleave, and the ring
can rarely lose one (both writers read the same index). The stub serialises its own bring-up prints
(PSCI `CPU_ON` returns once the started core has printed, waiting up to 100 ms).

First M5 board run: the A76 entered the kernel, made the same four EL2 calls as under QEMU and then took an
exception on SP_EL1 before the kernel had per-CPU data; XNU's handler then waits forever (`wfe` at
`0xfffffe0009ece754`, seen by the monitor's PC samples). With the RAM log the kernel is now patched by
`boards/rk3588-common/el1_fatal_report.py`: that `wfe` becomes `hvc #0x4d46`, and the stub prints
`[EL2] EL1 FATAL before cpu data` with ESR/ELR/FAR/SPSR/SP/VBAR_EL1, the instruction words around ELR, the
registers and the EL2 traps before it, then parks the core. `rk3588_profile_qemu.py --el1-fault-at VA`
(repeatable) injects `udf #0` to test it.

QEMU reference, idle in the single-user shell: thousands of WFI traps at one PC, `cntv_ctl=1` (virtual
timer armed), `igrpen1=1`, `pmr=0xf8`, `waker=0`, PPI 27 enabled in `isenabler0`.

## Verified

On QEMU (`tests/test_rk3588_m3_card.py`, with `MALUM_SLOW_TESTS=1`): QEMU's own U-Boot runs the qemu profile
card (PL011, no watchdog), Malum runs for 60 s, and the QEMU monitor resets the machine. The second pass
then saves a ring equal to the console output from the stub banner to the reset, and the canary is intact.
`rk3588_profile_qemu.py --ramlog [--heartbeat 10]` checks the ring against the console up to the single-user
shell; with `--a76` it requires the same bytes up to interleaving (none extra, at most 16 lost).
