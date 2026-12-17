# RK3588 bring-up log

One line per boot attempt: date, target, image hashes (first 16 hex digits of SHA-256), how far it got,
and the last relevant console output. Apple inputs are from `UniversalMac_27.2.1_26B131_Restore.ipsw`
and are never committed.

| Date | Milestone | Target | Kernel image (`vma2_arm64_e.img`) | Ramdisk (`ramdisk_gpt.raw`) | Reached | Last output |
| --- | --- | --- | --- | --- | --- | --- |
| 2026-12-17 | M0 | QEMU 10.0.13 virt, `cortex-a76` x4, EL2, GICv3, 4 GiB | `db09bc9f0b947c02` | `a7d335d588797260` | Single-user shell after 37 s. `hw.ncpu: 4`, `hw.activecpu: 4`, `hw.pagesize: 16384`, `hw.memsize: 3154116608`; IOClass `AppleARMGICv3` matched `ARM,gicv3`; root `/dev/disk1s1` (APFS ramdisk, read-only) | `localhost:/ root#` answering `uname`, `sysctl`, `ioreg`, `mount` |
| 2026-12-17 | M1 | QEMU 10.0.13 virt, `cortex-a76` x4, EL2, GICv3, 1 GiB; `hello-el2-qemu.img` (`8dcaee74417e05af`) | — | — | `M1 SUMMARY board=qemu-virt cores=4 pass=4 fail=0`, at the `-kernel` address and loaded at `0x47e00000`; PSCI 1.1; `SYSTEM_RESET` on `r` reboots | `M1 DONE` |
| 2026-12-17 | M2 prep | QEMU 10.0.13 virt, `-smp 113` (RK3588 MPIDR layout), one-CPU device tree, vCPU 0 as the boot A55; `rk3588_affinity.py` (commit 2aee01e; M0 harness device tree with cpu1–cpu3 dropped; replaced by `rk3588_profile_qemu.py`) | `db09bc9f0b947c02` | `a7d335d588797260` | Single-user shell after 55 s | `localhost:/ root#` |
| 2026-12-17 | M2 prep | Same layout, device tree and boot_args from `boards/rk3588-common/rk3588_boot_data.py` (RK3588 memory size, no PL031), timer and MMIO retargeted to QEMU; `bringup/qemu-gicv3/rk3588_profile_qemu.py` | `db09bc9f0b947c02` | `a7d335d588797260` | Single-user shell after 118–129 s. Without an RTC two waits add about 60 s and the clock starts at 1970-01-01; with QEMU's PL031 restored the same boot takes 54 s | `localhost:/ root#` |
| 2026-12-17 | M3 prep | Packed boot image (`boards/rk3588-common/pack_rk3588.py`, qemu target: PL011, QEMU timer and MMIO) loaded at `0x100000000`, stage 1 entered at EL2, `-smp 113`; `bringup/qemu-gicv3/rk3588_profile_qemu.py` | `db09bc9f0b947c02` | `a7d335d588797260` | Stage 1 copied six payloads (ramdisk included), EL2 stub, kernel; single-user shell after 111 s | `localhost:/ root#` |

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
