# RK3588 bring-up log

One line per boot attempt: date, target, image hashes (first 16 hex digits of SHA-256), how far it got,
and the last relevant console output. Apple inputs are from `UniversalMac_27.2.1_26B131_Restore.ipsw`
and are never committed.

| Date | Milestone | Target | Kernel image (`vma2_arm64_e.img`) | Ramdisk (`ramdisk_gpt.raw`) | Reached | Last output |
| --- | --- | --- | --- | --- | --- | --- |
| 2026-12-17 | M0 | QEMU 10.0.13 virt, `cortex-a76` x4, EL2, GICv3, 4 GiB | `db09bc9f0b947c02` | `a7d335d588797260` | Single-user shell after 37 s. `hw.ncpu: 4`, `hw.activecpu: 4`, `hw.pagesize: 16384`, `hw.memsize: 3154116608`; IOClass `AppleARMGICv3` matched `ARM,gicv3`; root `/dev/disk1s1` (APFS ramdisk, read-only) | `localhost:/ root#` answering `uname`, `sysctl`, `ioreg`, `mount` |

Kernelcache `kernelcache.release.vma2` from the IPSW: `bf8ef63d829e72a0`. Translation: 538,707 instructions rewritten
by `malum_xlate.py`; EL1 shim 5,311 B injected at `0xfffffe0008d80000`.

## M0 notes

- `scripts/check.sh` passes on the fork (234 host tests at the time of writing, EL2 stubs 8,552 B Pi 5 / 7,784 B QEMU).
- Upstream's `boot_vma2_qemu.py` no longer ran: it read `ramdisk.raw` and `ramdisk.trustcache`, which
  `extract_ipsw.py` stopped writing, and used `rd=md0`, which fails on APFS ramdisks. It now uses
  `malum_pack.py`'s memory layout and APFS ramdisk properties (`boot-ramdmg-extents`, `rd=disk1s1 -s`).
- Seen in the log and not yet investigated: `Couldn't alloc class "AFKResource"` while `ioreg` runs, and
  `debug_log_init: Error!! gPanicBase is still not initialized` early in boot.
