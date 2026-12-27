# CPU affinity and the GICv3 driver on the RK3588

Status: accepted 2026-12-17 by the project owner. Replaces the plan's M2 hand-off to an A76 for M2 to M4.

## Context

Every RK3588 core has MPIDR Aff0 = 0 and the core number in Aff1: the A55s are `0x000`..`0x300`, the A76s
`0x400`..`0x700`. Malum's EL2 stub sets `VMPIDR_EL2` to `0x80000000 | n` (n = 0..3) and the vma2 device tree
gives `cpuN` `reg` = n. On the Pi 5 (A76s at `0x000`..`0x300` behind a GIC-400) that only matters to the
kernel. On a GICv3 it also decides which redistributor and which SGI targets the driver uses.

What the 26B131 vma2 kernelcache does (addresses in `kernelcache.release.vma2`):

| Code | Behaviour |
| --- | --- |
| Reset vector, `0xfffffe0009ed0410` | `mrs x15, mpidr_el1; and x0, x15, #0xff`: finds the CPU's data by Aff0 only, compared with the topology `phys_id` (`cpuN` `reg`) |
| `ml_get_cpu_number`, `0xfffffe000a0aaf58` | Returns the CPU whose `phys_id` equals the argument `& 0xffff` (Aff1:Aff0), or -1 |
| `AppleARMGICv3::mapGICMemory`, `0xfffffe0007fafad8` | Walks the redistributor region in 128 KiB frames, passes `GICR_TYPER[47:32]` to `ml_get_cpu_number`; logs "No CPU for phys_id" and skips on -1, panics if a CPU has no frame |
| `AppleARMGICv3::initBankedInterface`, `0xfffffe0007fafeb8` | Wakes and configures (`GICR_WAKER`, `GICR_IGROUPR0`) the frame recorded for the current CPU number |
| `AppleARMGICv3::sendIPI`, `0xfffffe0007faf9bc` | Writes `ICC_SGI1R_EL1` with Aff1 = `phys_id[15:8]` and target bit `phys_id[3:0]` |

So the reset vector needs `reg` to match the virtual MPIDR's Aff0, while the GIC driver treats `reg` as the
real hardware affinity. With Malum's numbering, an A76 running as CPU 0 would get the A55 core 0's
redistributor: its timer PPI would be enabled on the wrong core.

## Decision

Boot XNU on the RK3588's boot core, the A55 with MPIDR `0x000`, as a single CPU for M2 to M4: `cpu0` `reg` 0,
virtual MPIDR equal to the real one, no hand-off and no driver patch. Both core types implement ARMv8.2-A;
M1's register dump confirms the A55 meets the same checks before M3.

For the A76s (M5), keep the virtual MPIDRs but number them 4..7 (`reg` and `VMPIDR_EL2` Aff0), and patch
AppleARMGICv3 so the driver uses Aff1 as `phys_id` (`boards/rk3588-common/gicv3_affinity.py`):
`ubfx x22, x25, #32, #16` in `mapGICMemory` becomes a call to a five-instruction shim (Aff1 if Aff0 is 0,
else `0xffff`, which matches no CPU), and `sendIPI` takes Aff1 from `phys_id` with target-list bit 0. The
stub's PSCI translation (`n << 8`) then matches the Pi 5's. The stub hands off from the boot A55 to the A76
`0x400` (PSCI `CPU_ON` into its secondary path with boot_args), and the A55 runs the monitor.

`mapGICMemory` keeps the last frame that matches a CPU. On the RK3588 Aff0 is always 0, so a plain
`ubfx #40, #8` would do; the Aff0 test is there for QEMU, where vCPUs 64..79 all have Aff1 4, so that the
same patch can be tested there.

The kernel has a third lookup, outside the kext: `pe_fiq_init` compares `MPIDR[15:0]` with
`GICR_TYPER[47:32]` to wake the CPU's redistributor. The patch compares the virtual Aff0 as Aff1 there. The
first QEMU runs missed it because vCPUs 4..7 have frames with affinity 4..7; with `--a76` the device tree's
GICR region now starts at vCPU 64's frame, so such a mismatch fails as on the board.

## Alternatives

- Hand off to an A76 with Malum's numbering (the plan's M2): the redistributor mix-up above.
- Use real MPIDRs as `reg` and patch the kernel's MPIDR masks to `0xffff`: seven or more kernel sites
  (`and #0xff`, `bfxil #0, #8`) instead of three in one kext, with wider effects on per-CPU code.

## Evidence

`bringup/qemu-gicv3/rk3588_profile_qemu.py` boots the M0 kernel on QEMU virt with `-smp 113`, where vCPUs
0, 16, ..., 112 carry the RK3588's MPIDRs and the redistributor region has 113 frames, and with the
one-CPU device tree of `boards/rk3588-common/rk3588_boot_data.py` (MMIO and timer retargeted to QEMU's).
It reaches the single-user shell on vCPU 0 (2026-12-17). The "No CPU for phys_id" lines are `kprintf`
output and do not reach the serial log with these boot-args. A negative test of the A76 hand-off needs
the stub changes of M5 and is not run yet.

With `--a76` (2026-12-21) the same runner puts the kernel on vCPUs 64, 80, 96 and 112 (MPIDRs
`0x400`..`0x700`): the stub hands off to vCPU 64, the kernel starts the other three through PSCI, and the
single-user shell reports `hw.ncpu: 4`, `hw.activecpu: 4`; four background shell loops complete. With
`--secure-gic` as well (timer as a Group 1 IRQ in all four frames, as on the board) the shell is reached in
about 105 s (`tests/test_rk3588_gicv3_affinity.py`, slow test).

## Consequences

- M2 to M4 run on one A55 at bootloader clocks: slower than an A76, functionally the same ISA.
- M5 owns the A76 work: the AppleARMGICv3 patch in the board layer, with tests, and the stub's CPU
  numbering (`MALUM_BOOT_CPU`, `MALUM_MAX_CPUS`, `MALUM_PSCI_AFF1`). The patch is build-specific (26B131)
  and checks the original bytes.
- The patch assumes the RK3588's redistributor frame for core n reports affinity `n << 8`; the monitor
  prints the watched frame's `GICR_TYPER` affinity (`aff=`) so the board run confirms it.
- Since 2026-12-27 the kernel may have all eight cores (`pack_rk3588.py --a55 4 --no-monitor`): the A55 that hands off goes off (PSCI
  `CPU_OFF`), and the kernel starts it last, as CPU 0 in the stub's numbering. With the monitor that core is taken, and seven are left.
