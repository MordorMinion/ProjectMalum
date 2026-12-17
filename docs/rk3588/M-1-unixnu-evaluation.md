# M−1: UniXNU evaluation and decision

Date: 2026-12-17 · Status: decided, option (a)

## Decision

**Option (a): keep the ProjectMalum fork as the base and borrow UniXNU's RK3588 code and hardware findings.**
Option (b) can't deliver macOS on this SoC, and option (c) would throw away the most useful RK3588 material there is.

The deciding fact: UniXNU's macOS 27 profile is an arm64e profile and **requires native pointer
authentication (FEAT_PAuth)**. Its docs say devices without it "stay on arm64": iOS 16 and iPadOS 17 only.
The RK3588's Cortex-A76 and A55 cores have no PAC, so on this SoC UniXNU can only ever run iPadOS 17.
ProjectMalum's ahead-of-time translator (kernelcache, kexts and the userspace pager) is the only
available way to run macOS 27 on an A76. Option (b) would mean grafting that translator onto UniXNU's
source-built XNU and prelinked kexts. Nobody has done that; it would be a research project of its own.

## What was evaluated

| Repository | Revision | License | Last commit |
| --- | --- | --- | --- |
| UniXNU/UniXNU | 036dcad | BSD-2-Clause-Patent | 2026-12-16 |
| Ken-u/UniXNU-rk3588-common | 10df4ce | BSD-2-Clause-Patent | 2026-11-08 |
| Hange777/UniXNU-opi5plus | ecd0df2 | per-file SPDX BSD-2-Clause-Patent, **no LICENSE file** | 2026-11-13 |
| Ken-u/UniXNU-evb10 | 8ae5c74 | BSD-2-Clause-Patent | 2026-11-08 |
| Ken-u/UniXNU-orangepi5 (RK3588S) | 729ba25 | BSD-2-Clause-Patent | 2026-11-08 |
| Ken-u/Rk3588Emmc | f871660 | BSD-2-Clause-Patent | 2026-10-29 |
| Ken-u/Mali | 7167b67 | BSD-2-Clause-Patent | 2026-11-07 |
| Ken-u/MaliMetal | ed4d549 | BSD-2-Clause-Patent | 2026-11-06 |
| Ken-u/uefi-orangepi5 | 8beaee5 | BSD-2-Clause-Patent | 2026-11-06 |
| Cam396/ProjectMalum (for comparison) | 1bdb015 | MIT | 2026-12-16 |

Read at the revisions listed; nothing from them is vendored into this repository yet.

## How the two projects differ

| | ProjectMalum | UniXNU |
| --- | --- | --- |
| Kernel | Apple's binary `vma2` kernelcache, statically translated (`malum-xlate`) | XNU built from public source (xnu-12377), with Apple kexts prelinked from the IPSW |
| PAC on a CPU without it | Rewritten ahead of time in the kernel, the kexts and userspace pages (via the pager) | Not supported: arm64e profiles need hardware PAC |
| OS on RK3588 | macOS 27 (not yet ported) | iPadOS 17.7.11 only |
| Boot | Pi firmware → EL2 stub → kernel (plan: U-Boot `booti`) | edk2-rk3588 UEFI → DarwinBoot |
| Board drivers | C++ kexts against Apple's binary KPI | Static archives force-loaded into the source-built kernel |
| RK3588 status | Not started; listed in ROADMAP P3 | Orange Pi 5 Plus reaches the iPadOS home screen (below) |

## State of UniXNU on the Orange Pi 5 Plus

The plan expected an early or broken image. The real state is much further along. Hange777/UniXNU-opi5plus
(derived from the EVB10 port, 18 logged hardware rounds on 2026-11-12/13) reports:

- iPadOS 17.7.11 boots to `SpringBoard`, with 250+ processes, reaching the **home screen**.
- HDMI at 2560x1440 through the edk2 **GOP framebuffer** with direct scanout, about 50 fps in animations.
- Mali-G610 in use by the compositor (Mesa PanVK through a Metal-to-Vulkan bridge).
- Real USB keyboard and mouse through a polled OHCI driver (USB 2 ports only, no hubs).
- Storage: a microSD card read in programmed-I/O mode at about 11.5 MB/s. This is the main bottleneck: SpringBoard
  freezes while paging in assets.
- Open problems: white blocks on screen, app launches freezing the UI, no network.
- This is the **8 GB** board without an eMMC module.

None of the RK3588 repos has been updated since 2026-11-13. UniXNU's main repo is now focused on the
Xiaomi Pad 6S Pro (SM8550).

## Optional hardware boot test (planned in M−1): deferred

The plan asked us to boot UniXNU's image on our board. I recommend not making that a gate:
- No prebuilt image is published. The Orange Pi 5 Plus repo has no firmware repo (`uefi-opi5plus` "does not exist
  yet") and documents its boot flow only as "the vendor loader and this repository's payload volume".
- A build needs UniXNU's Linux Mach-O toolchain (including a patched clang build), the iPadOS 17.7.11 IPSW,
  the Mali CSF firmware from a Rockchip BSP image, and a Data seed, whose `--skip-setup` step needs macOS.
- The result can't change the decision: the PAC requirement already settles it.

It's still worth keeping as a **fallback**: if M3 stalls, a known-good XNU on our own board separates
board and lab problems from translator problems.

## What to borrow, by milestone

Copy code (with its license) from files with a clear BSD-2-Clause-Patent LICENSE. Treat the opi5plus repo as
reference only until its author confirms the license, because it has SPDX tags but no LICENSE file or copyright line.

| Milestone | From UniXNU | Use in our fork |
| --- | --- | --- |
| M1–M2 | `rk3588.dtsi`: GIC-600 GICD `0xfe600000`, GICR `0xfe680000` (+1 MiB); UART2 `0xfeb50000` (DW APB 16550, 1.5 Mbaud as left by the firmware); CPU MPIDRs A55 `0x000–0x300`, A76 `0x400–0x700` (core = Aff1) | Our Apple device tree data |
| M2 | **The boot core is an A55 (MPIDR 0).** PSCI `CPU_ON` starts secondaries **at EL2**. A secondary reads `cpu_ttep`/TCR with its MMU off, so the boot CPU must clean them to PoC before `CPU_ON`, or the core hangs when it enables its MMU (`rk3588-smp-el2.patch`) | Design of the EL2 stub and the A76 hand-off |
| M2 | 8 GB Orange Pi 5 Plus RAM banks: `0x0020_0000` (3.83 GiB), `0x1_0000_0000` (4 GiB), `0x2_f000_0000` (256 MiB) under edk2. UniXNU declares only the 4 GiB bank above 4 GiB | Memory node; re-check under U-Boot |
| M3 | `rk3588-pe-serial-16550.patch`: register use of the DW 16550 | The `pl011_putc` replacement |
| M3–M5 | GIC-600: ICC system registers and `ICC_SGI1R_EL1` IPIs **work from non-secure EL1**. A reported failure was a Darwin-assembler bug (`;` starts a comment), not hardware | Lowers the GICv3 risk; still verify Apple's AppleARMGICv3 in M0 |
| M5 | Scheduler sees one core type; list A76 cores first. `cpumask` and `sched-slowcpus` approach for the A55s | If and when the A55s are enabled |
| M6 | `Rk3588Emmc` (DWC MSHC eMMC host, block driver, tested on EVB10) | Reference for `drivers-rk3588/sdhci-dwcmshc` |
| M8 | `Rk3588Xhci`: header-only xHCI core plus a strict host-side model test. Note that under edk2 the **firmware** powers the PHYs and puts the DWC3 in host mode; under U-Boot we may have to do that ourselves | Reference for USB PHY and DWC3 glue |
| M9 | edk2-rk3588 leaves a working GOP framebuffer on this board's HDMI (it shows up as HDMI1). Answers open question 1 for UEFI | Fallback boot path if U-Boot gives no framebuffer |
| M10 | **`Ken-u/Mali`**: a 3.3k-line Mali-G610 CSF kernel driver (power, firmware load, MCU, 4K GPU page tables, CSGs, tiler heaps, syncobjs) with a Panthor-style user client. **`MaliMetal`**: a libdrm stand-in plus Mesa patches for Darwin | Replaces most of the planned from-scratch GPU work (next section) |
| After M11 | `Rk3588Dvfs`: SCMI clock IDs (CPUL 0, DSU 1, CPUB01 2, CPUB23 3, GPU 5), PMIC rails, and a PVTPLL finding: the clock follows the voltage, so a rate is real only at its own voltage | Frequency scaling and thermal control |

### Hardware cautions found by UniXNU

- **Video decoder soft reset:** pulsing `SOFTRST_CON(20)` bits hits the **DDR controller** and hangs the board.
  The decoder's own reset lines are `SOFTRST_CON(40)` bits 2–9.
- **Non-cacheable remaps:** Apple's pmap batch path doesn't flush a page that turns non-cacheable, so a dirty line
  overwrites DMA data. Malum already treats DMA as non-coherent on the Pi; keep that rule on the RK3588.
- **`SCTLR_EL1.UCT`:** Mesa reads `CTR_EL0` from EL0 and gets SIGILL without it.

## Changes this makes to the plan

1. **M10 (GPU) gets smaller and changes approach.** Upstream Malum's live GPU path already runs Mesa (Gallium V3D) in
   userspace through `libdrm-xnu`. On the RK3588 the same structure applies with Mesa's Panfrost/Panthor backend,
   using Ken-u/Mali as the kernel half. This replaces "write a Mali kernel driver plus an AIR→NIR→Valhall compiler
   from scratch". The main new work becomes porting the driver to Apple's binary KPI as a kext.
2. **Open question 1** (HDMI framebuffer at hand-off): answered **yes for edk2-rk3588 UEFI**, unknown for U-Boot.
   Keep U-Boot for M1–M4, and decide the boot path for M9 at M4.
3. **Open question 2** (GIC-600): partly answered. XNU's GICv3 handling works on this GIC (UniXNU), and Apple's
   own `AppleARMGICv3` runs the vma2 kernel on QEMU's GICv3 (M0). The GIC-600 itself is still checked at M3.
4. **Open question 4** (UniXNU): answered by this document.
5. **Rock 5B+:** UniXNU has no repo for it, so nothing changes.
6. **Upstreaming:** Malum's ROADMAP lists RK3588 under P3, so RK3588 board support is welcome upstream.

## Known gap checked at M0

Malum's README says `malum_pack.py` imports `appledt` and `nvram`, which were missing from the repo. Both are
present at `1bdb015`, and `malum_pack.py` imports cleanly (M0, see `bringup-log.md`).
