# RK3588 bring-up log

One line per boot attempt: date, target, image hashes (first 16 hex digits of SHA-256), how far it got,
and the last relevant console output. Apple inputs are from `UniversalMac_27.2.1_26B131_Restore.ipsw`
and are never committed.

| Date | Milestone | Target | Kernel image (`vma2_arm64_e.img`) | Ramdisk (`ramdisk_gpt.raw`) | Reached | Last output |
| --- | --- | --- | --- | --- | --- | --- |
| 2026-12-17 | M0 | QEMU 10.0.13 virt, `cortex-a76` x4, EL2, GICv3, 4 GiB | `db09bc9f0b947c02` | `a7d335d588797260` | Single-user shell after 37 s. `hw.ncpu: 4`, `hw.activecpu: 4`, `hw.pagesize: 16384`, `hw.memsize: 3154116608`; IOClass `AppleARMGICv3` matched `ARM,gicv3`; root `/dev/disk1s1` (APFS ramdisk, read-only) | `localhost:/ root#` answering `uname`, `sysctl`, `ioreg`, `mount` |
| 2026-12-17 | M1 | QEMU 10.0.13 virt, `cortex-a76` x4, EL2, GICv3, 1 GiB; `hello-el2-qemu.img` (`8dcaee74417e05af`) | — | — | `M1 SUMMARY board=qemu-virt cores=4 pass=4 fail=0`, at the `-kernel` address and loaded at `0x47e00000`; PSCI 1.1; `SYSTEM_RESET` on `r` reboots | `M1 DONE` |
| 2026-12-20 | M1 | **Orange Pi 5 Plus**, no serial console: M1 SD card (`bringup/hello-el2/sdcard.py`, commit 47b402b; U-Boot v2026.10 + TF-A v2.16 BL31 + rkbin DDR v1.24) from the SD card, report saved by the card's script; `docs/rk3588/evidence/m1-2026-12-20-orangepi5plus.log` (`19188dd88182d0f2`) | — | — | `M1 SUMMARY board=rk3588 cores=8 pass=8 fail=0`. All cores at EL2; boot core Cortex-A55 r2p0 at MPIDR `0x81000000` (MT bit set, core number in Aff1); A55 `0x100`–`0x300`, A76 r4p0 `0x400`–`0x700`; PSCI 1.1, `CPU_ON` rc 0 on all 7; 24 MHz; 16K granule, no PAC, LSE on all 8. Memory: 4 banks, 16,376 MiB (`0x200000`–`0xf0000000`, `0x1_0000_0000`–`0x3_fc00_0000`, `0x3_fc50_0000`–`0x3_fff0_0000`, `0x4_f000_0000`–`0x5_0000_0000`); memreserve `0x8d4e70`+`0x31190`; reserved `shmem@10f000` (SCMI, no-map) and a dynamic 160 MiB `hdmi-receiver-cma` | `M1 DONE. Returning to U-Boot.` |
| 2026-12-17 | M2 prep | QEMU 10.0.13 virt, `-smp 113` (RK3588 MPIDR layout), one-CPU device tree, vCPU 0 as the boot A55; `rk3588_affinity.py` (commit 2aee01e; M0 harness device tree with cpu1–cpu3 dropped; replaced by `rk3588_profile_qemu.py`) | `db09bc9f0b947c02` | `a7d335d588797260` | Single-user shell after 55 s | `localhost:/ root#` |
| 2026-12-17 | M2 prep | Same layout, device tree and boot_args from `boards/rk3588-common/rk3588_boot_data.py` (RK3588 memory size, no PL031), timer and MMIO retargeted to QEMU; `bringup/qemu-gicv3/rk3588_profile_qemu.py` | `db09bc9f0b947c02` | `a7d335d588797260` | Single-user shell after 118–129 s. Without an RTC two waits add about 60 s and the clock starts at 1970-01-01; with QEMU's PL031 restored the same boot takes 54 s | `localhost:/ root#` |
| 2026-12-17 | M3 prep | Packed boot image (`boards/rk3588-common/pack_rk3588.py`, qemu target: PL011, QEMU timer and MMIO) loaded at `0x100000000`, stage 1 entered at EL2, `-smp 113`; `bringup/qemu-gicv3/rk3588_profile_qemu.py` | `db09bc9f0b947c02` | `a7d335d588797260` | Stage 1 copied six payloads (ramdisk included), EL2 stub, kernel; single-user shell after 111 s | `localhost:/ root#` |
| 2026-12-21 | M3 prep | RAM log (`pack_rk3588.py --ramlog`, qemu target, PL011 ring block): `rk3588_profile_qemu.py --ramlog`, then the M3 card (`bringup/m3-ramlog/m3_card.py`, qemu profile) under QEMU's U-Boot with a monitor `system_reset` after 100 s | `db09bc9f0b947c02` | `a7d335d588797260` (first run only) | Ring equals the serial console up to the single-user shell (29,776 bytes, two stray NULs from console init). Card: pass 1 booted Malum; after the reset, pass 2 saved `m3-ramlog.bin`, equal to the console from the stub banner to the reset (19,616 characters), `m3_canary=intact` | `localhost:/ root#`; `M3: saved m3-ramlog.bin and m3-result.txt` |
| 2026-12-21 | **M3** | **Orange Pi 5 Plus**, boot A55, one CPU, no serial console: M3 RAM log card (commit 8745b10; `malum-rk3588-ramlog.img` `67a8bb8cb75d15e8`); console saved after the watchdog reset; `docs/rk3588/evidence/m3-2026-12-21-orangepi5plus.log` | `db09bc9f0b947c02` (console ring block) | — | **Kernel reached `bsd_init`**: Darwin banner, VM bootstrap (169,966 free pages), IOKit (ApplePSCI 1.1, AMFI, Sandbox, ACM), BSD copyright banner, MAC framework. Then silent: the last line comes about 0 s before AMFI's developer-mode line under QEMU, so no QEMU wait explains it; no panic text, no EL2 fault. RAM survived the reset (`m3_canary=intact`); `CRU_GLB_RST_ST` read 0 and `reset_reason` was not set | `using 3413 buffer headers and 3413 cluster IO buffer headers` |
| 2026-12-21 | M3 diag | **Orange Pi 5 Plus**, heartbeat card (commit 221144d) | — | — | Same 14,308-byte log and no `[EL2 HB]` line: the kernel never trapped to EL2 after its first seconds, so it was not idle | — |
| 2026-12-21 | M3 diag | **Orange Pi 5 Plus**, monitor-core card (commit 6507634): A55 core 1 at EL2 samples core 0 through CoreSight `PMPCSR` and the GIC; `docs/rk3588/evidence/m3-2026-12-21-orangepi5plus-monitor.log` | — | — | **IRQ storm on the virtual timer.** Only 10 EL2 traps ever, no WFI; PPI 27 pending in every sample (active in one); all PC samples at EL1 in the exception vectors, `sleh_irq`, `AppleARMGIC::handleInterrupt`, acknowledge and EOI. Cause: `AppleARMGICv3::initBankedInterface` puts PPIs 25..30 in Group 0 (`IGROUPR0 = 0x81ffffff`) to take the timer as FIQ; TF-A runs the GIC with security enabled, so that write is ignored, the timer stays a Group 1 IRQ, and `handleInterrupt` EOIs vector 27 without a handler | — |
| 2026-12-21 | M4 prep | QEMU, RK3588 profile with `--secure-gic` (monitor core keeps PPIs in Group 1, as on the board) | — | — | Without the patch: same signature as the board (sync=0xa, no WFI, PPI 27 pending, boot stalls). With `boards/rk3588-common/gicv3_timer_irq.py` (hook after the acknowledge in `handleInterrupt`: vector 27 calls `rtclock_intr` as `sleh_fiq` does): single-user shell in 105 s | `localhost:/ root#` |
| 2026-12-21 | **M4** | **Orange Pi 5 Plus**, boot A55, one CPU, no serial console: M4 card (commit e2d7b19: `gicv3_timer_irq`, 356 MiB ramdisk, watchdog deadline 240 s); `docs/rk3588/evidence/m4-2026-12-21-orangepi5plus.log` and `-monitor.log` | — | — | **Single-user shell on the board**, 90–100 s after the stub starts (about 60 s of it is the RTC wait, #15). Ramdisk root `disk1s1` mounted, launchd in single-user mode, `sh`/`bash` started. Afterwards the kernel idles normally: WFI traps continue, PPI 27 fires and is serviced, monitor PC samples sit in the stub's WFI wait. From Non-secure the GIC reads `GICD_CTLR=0x12`, `IGROUPR0=0` (RAZ/WI) | `localhost:/ root#` |
| 2026-12-21 | M5 prep | QEMU, RK3588 profile with `--a76` (kernel on vCPUs 64, 80, 96, 112: MPIDRs `0x400`..`0x700`), `boards/rk3588-common/gicv3_affinity.py`, stub hand-off from vCPU 0 | `db09bc9f0b947c02` | `a7d335d588797260` | Single-user shell after 105 s with all four CPUs entered through PSCI; `hw.ncpu: 4`, `hw.activecpu: 4`, four background shell loops complete. Same with `--secure-gic` (timer as IRQ in all four frames) | `localhost:/ root#` |
| 2026-12-21 | M5 attempt 1 | **Orange Pi 5 Plus**, M5 card (commit ba0de98: hand-off to A76 `0x400`, `gicv3_affinity`); `docs/rk3588/evidence/m5-2026-12-21-orangepi5plus.log` and `-monitor.log` | — | — | Hand-off works: CPU_ON rc 0, the A76 enters the kernel as CPU 4 and makes the same four EL2 calls as under QEMU (last: the `0x8300ff01` probe). Then stops before the first console line. GICR frame 4 reports affinity `0x400` (the patch's assumption holds). CoreSight PC samples (from 30 s): all at `0xfffffe0009ece754`, the `wfe` loop that `fleh_synchronous_sp1` enters when an exception is taken on SP_EL1 with no cpu data (on QEMU, e.g. a fault inside the SP0 vector prologue). Next card reports ESR/ELR/FAR_EL1 (`el1_fatal_report`) | `[EL2 HVC/SMC] fid=0x000000008300ff01` |

Kernelcache `kernelcache.release.vma2` from the IPSW: `bf8ef63d829e72a0`. Translation: 538,707 instructions rewritten
by `malum_xlate.py`; EL1 shim 5,311 B injected at `0xfffffe0008d80000`.

## M0 notes

- `scripts/check.sh` passes on the fork (234 host tests at the time of writing, EL2 stubs 8,552 B Pi 5 / 7,784 B QEMU).
- Upstream's `boot_vma2_qemu.py` no longer ran: it read `ramdisk.raw` and `ramdisk.trustcache`, which
  `extract_ipsw.py` stopped writing, and used `rd=md0`, which fails on APFS ramdisks. It now uses
  `malum_pack.py`'s memory layout and APFS ramdisk properties (`boot-ramdmg-extents`, `rd=disk1s1 -s`).
- Seen in the log and not yet investigated: `Couldn't alloc class "AFKResource"` while `ioreg` runs, and
  `debug_log_init: Error!! gPanicBase is still not initialized` early in boot.

## M1 notes

- `bringup/hello-el2` is built and checked in QEMU only. It also reports the FDT memreserve entries and
  `/reserved-memory` regions (checked in QEMU with a test DTB carrying both). The board run is pending
  (Orange Pi 5 Plus, 32 GB, mainline U-Boot; serial adapter on order); record the image sha256 `build.py`
  prints with the result.
- The A76 hand-off is deferred to M5 by `docs/rk3588/cpu-affinity-and-gic.md` (accepted 2026-12-17).

M1 on the board (2026-12-20), notes for M2:

- Malum's physical range `0x3ff80000`–`0xeef04000` (`MEM_SIZE` `0xAC000000`) lies inside DRAM bank 0 and
  clear of every reservation: BL31 sits at `0x40000` below the bank, SCMI shared memory at `0x10f000`, the
  memreserve at `0x8d4e70`–`0x906000`. `hdmi-receiver-cma` is a Linux pool placed at Linux run time; XNU
  ignores it. So `pack_rk3588.py` needs no `--reserved` for this firmware.
- U-Boot reported 16,376 MiB, half the 32 GB the board is believed to have (issue #12).
- The A55 differs from the A76 (and the Pi 5) in `CTR_EL0`: IDC=0 (data cache clean to PoU needed for
  instruction coherence) and a VIPT L1 I-cache. `ID_AA64PFR0_EL1` CSV2 and CSV3 are 0. M2 runs the
  translated kernel on the A55; watch for self-modifying-code paths that skip `dc cvau`.
