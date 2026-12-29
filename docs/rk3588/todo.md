# To do

Open issues and plans of the RK3588 port, the ones that matter most first in each part. Take a line out when it is done, and put
what was measured into [bringup-log.md](bringup-log.md). What needs somebody at the board is in [hands-on.md](hands-on.md).

## Next

- [ ] **Total War: ATTILA (arm64, Metal) from Steam** starts, looks right and goes through its benchmark, a battle around a town
      ([performance.md](performance.md)). Not tried: a whole battle or campaign, sound, online.
  - [ ] At the highest settings 1920x1080 has 3 pictures a second, with more than 200 ms of the GPU for each. Which of the settings cost that
  - [ ] With Metal's performance HUD switched on for all programs it often stays at the first picture (29 December: 2 of 2 starts; without the HUD 3 of 3 were fine).
        What is known: every command buffer that was committed is done, no drawable is taken, the game has made its next command buffer, and its main thread waits
        for a semaphore of its own. `CAMetalDisplayLink` is silent then, but so it is when all goes well. The fix for `dispatch_sync()` did not change it
- [x] **A kernel panic restarts the board** (29 December), after 2 s. The kernel had no memory for its report and panicked again while writing it, and its
      boot-arg `debug` had it wait for a debugger. The Raspberry Pi's boot-args have that bit (0x4) too
  - [ ] The report survives the restart in memory ("iBoot didn't extract panic log from previous session crash"), but nobody makes a file of it, as iBoot does on a
        Mac. The loader could
- [ ] **Night Shift:** the display controller does its part, with the colours that Pectin's tests have for 2700 K, but macOS does not send them. It says itself that
      televisions and projectors get none, and takes the NanoKVM for one (96 x 54 cm). A kernel that called it a monitor of 27 inches did not change
      that. `corebrightnessd` also starts before WindowServer here and finds no display until it is restarted. Look again with a real monitor
- [ ] **The main project's new folders** (`docs/BOARDS.md` there, 28 December). The merge of v0.3.5 is its step 1 for older branches; the other steps move this
      branch's files to `drivers/experimental/rk3588/`, `boards/experimental/orange-pi-5-plus/` and `core/`
  - [ ] Its order for the RK3588 is small parts: interrupts and serial output, then a disk, then network and USB, then HDMI, the GPU last. Cam396 and
        kuudori agreed in #57 that this port does the first two, and that the Orange Pi 5 Plus is its board
    - [x] Part 1, [#72](https://github.com/Cam396/ProjectMalum/pull/72) (28 December): kernel, serial console and interrupts, run on the board
          Cam396 made it the shared base for all RK3588 boards on 29 December (in #74). Their order: #72, #73 (0x6e3078's hooks in `core/`), the ROCK 5B as a small
          board on top of #72, more cores, RAM above 4 GiB, 0x6e3078's SD driver. When #73 is in and has run on a board, its console and timer replace #72's
    - [x] Before part 2: `klog()`'s part for numbers, the NVMe driver and its helpers in `core/`
          ([#75](https://github.com/Cam396/ProjectMalum/pull/75), [#76](https://github.com/Cam396/ProjectMalum/pull/76),
          [#84](https://github.com/Cam396/ProjectMalum/pull/84)): merged
    - [x] Part 2: NVMe on the Orange Pi 5 Plus, read-only: [#89](https://github.com/Cam396/ProjectMalum/pull/89) and [#95](https://github.com/Cam396/ProjectMalum/pull/95), merged on 29 December
    - [ ] RAM above 4 GiB on the Orange Pi 5 Plus: 11.9 GiB instead of 2.7, tried on the board. [#112](https://github.com/Cam396/ProjectMalum/pull/112) (29 December)
    - [ ] More cores: 0x6e3078's part, after #73. Offer a test on the Orange Pi 5 Plus
    - [ ] Part 3: writing to it, on a drive that can be lost. Still to do: the drive's vendor and device number; macOS cuts its requests to the 128 KiB that this
          Intel drive takes, which made it 447 MB/s instead of 1200 in our branch; the time the PCIe controller gets for the last writes
    - [ ] **No `malum_sd_rw=1` until this is done:** 0x6e3078's SD driver, which this branch has too (`malum-kext/dwmmc_rk3588.cpp`), does not look at the card's
          error bits after a write, so a write that the card refused can count as done (Cam396 in #77, 29 December; the same here). Without that boot-arg the
          card is read-only. Take the corrected version over from #77, also if parts are written again because of the question about their source
    - [ ] x86 programs on the A55 cores: they have 4 KiB pages, where `IC IVAU` of the kernel's address may miss (see the log of 29 December). Our shim has
          `IC IALLUIS`; not tried, as Rosetta is not installed on the board
- [ ] From Cam396's last run of #66 (merged on 29 December): in 2 of 160 runs `Math.trunc()` stayed at 60 ns for more than six seconds while `floor` and
      `round` were fast, so there is a second, rarer cause. Never wrong. And two small things: `if (!is_frint(old)) return false;` before the compare and
      swap in `jit_code.cpp`, and with the vector path off a site that stays takes the kext's lock at every trap
- [ ] JavaScript's `switch` on numbers that are not whole takes 50 to 106 ns: the same `FRINT32Z`, but `FCMP` has its operands the other way round, which
      `frint_site.h` does not recognise. `%` (222 ns) has no conversion before it, so it needs another idea
- [ ] One ray in a few 100,000 of `tests/rays.m` hits another triangle than in the calculation, or none, in random scenes: 4 of 48 runs, with this driver
      and the one before. Whether it goes along an edge, where both are right
- [ ] **Most games are slower than in Linux** (69 to 110 %, [performance.md](performance.md)). vkQuake is the game to measure Metal with: it is the
      same source on both systems and works the GPU. To find out, in this order:
  - [ ] The OpenGL games: Doom 3 101 of 138, OpenArena 143 of 173, Luanti 147 of 202. The thread that translates OpenGL to Metal sets
        the pace in Doom 3: 91 % busy, half of it Apple's own code. This port's driver is 26 %, spread thinly: recording a draw 9,
        `-commit` 6, buffers over the program's memory 3 (an import into the GPU for each)
  - [ ] vkQuake without ambient occlusion: 342 of 391
  - [ ] Multisampling together with effects that break up the pass: all samples go to memory and back
  - [ ] How many GPU cycles a picture takes in macOS, for the game and for WindowServer's drawing
  - [ ] What WindowServer and `malum_gpud` read and write for each picture: beside a game they slow memory by 20 % more than Weston
  - [ ] SuperTuxKart with OpenGL, 62 of 91: waits for the thread that translates OpenGL, as Doom 3 does
- [ ] **Overclocking the processor, the GPU and the memory.** Where they are now ([bringup-log.md](bringup-log.md)):
  - [ ] A76: set to 2400 MHz at 1000 mV, measured 2155, as TF-A takes the clock from a ring oscillator that follows the voltage and the chip. To
        find out: whether another source of the clock or more voltage gives the full 2400, and how much is possible beyond
  - [ ] A55 and L3 cache: 1800 MHz at 950 mV
  - [ ] GPU: 1000 MHz at 850 mV, the last step in Linux' table. More means a rate and a voltage that nobody vouches for
  - [ ] Memory: LPDDR4X at 2112 MHz, as Rockchip's program (rkbin) says that sets it before U-Boot runs. Games may gain most from
        it, since WindowServer and `malum_gpud` slow memory (above). **Only with somebody at the board:** with a wrong setting it does not start
        any more, and the program lies in the SPI flash
  - Each step with checksums on all cores, the GPU's tests, the temperature and the over-temperature reset, as for the steps before; and
    the numbers in [performance.md](performance.md) stay those at the usual clocks, on both systems
- [ ] **More instructions that this processor lacks and the kernel imitates.** Counted (`malum_trapstat=1`): games, Steam, Safari, LibreOffice, compiling,
      copying and packing files, encryption, Python, video. Done: `LDRAA`, `LDAPUR`, `STLUR`, `EOR3`, `BCAX`, and `FRINT32Z` in JavaScript
      ([README](../../malum-xlate/README.md)). Left, with 105 ns each:
  - [ ] `FJCVTZS`, for `x | 0` of numbers with a fraction in JavaScript. Nothing does the same in its place, and there is no room for other
        instructions in reach of a branch: macOS surrounds the code of Safari's pages with guards and refuses to take one away
  - Rare: `EOR3` and others of FEAT_SHA3 for checksums in Python and in Spotlight's `corespotlightd`
- [ ] **The Witcher 2 (arm64, OpenGL) from Steam** starts, plays its videos, looks right and can be played, with medium settings. Menu 57 to 59
      pictures a second, the first view of the tutorial 18.9 at 1280x720:
  - [ ] **The GPU sets the pace.** A recording of one picture at 1280x720 has 69 passes: with a wait after each, 12.4 ms of the processor and 55.6 of the GPU
        (65 before colour buffers were compressed). 14 of them are the scene, 794 draws with 675,000 vertices and four targets, 5.6 the lights, 3.6
        what is transparent, 3.0 the shadows, 2.7 a count of brightness in 21,600 points. Nothing sticks out any more. The R32F picture of
        the depth is not compressed, as Mesa has no such format. 1920x1080 has 9.2 pictures a second, for 2.25 times the pixels
  - [ ] OpenGL's thread waits for handlers in `-commit` for 16 % of the time, which leaves the GPU without work now and then
  - [ ] Sound, and a longer game. Metal's HUD does not appear, as the game draws with OpenGL: the kernel's count of new surfaces tells the rate
- [ ] **Rosetta 2, for games that are for Intel processors only,** as most older ones for the Mac are: ProjectMalum has it on the Raspberry Pi
      ([ROSETTA.md](../ROSETTA.md)), 8 to 80 times slower than native. Not tried here. It needs Apple's files from the owner's own copy of macOS, about 6 GB.
- [ ] **Apple Account and App Store: signing in fails,** "An unknown error occurred", before the password matters. macOS first registers the
      machine at Apple. Apple's server answers, and the next step fails on the board (`ADIProvisioningEnd failed. Error: -43004` from `akd`,
      each of over 2,000 times since 24 December); after some tries the server answers 503. The likely reason: to macOS this is a
      `VirtualMac2,1`, whose identity [comes from the Secure Enclave of the Mac it runs on](https://developer.apple.com/documentation/virtualization/using-icloud-with-macos-virtual-machines),
      and here there is neither that nor a serial number. An identity made up or taken from a Mac is not an answer: that would deceive
      Apple's servers and puts the account at risk. So no Pages and no Numbers, which Apple offers in the App Store only.
- [ ] **No SD card:** all that is needed lies on the SSD, and a UEFI in the SPI flash can start it ([HOWTO](HOWTO.md#without-a-card)). To do: the
      first start with the card pulled out ([hands-on.md](hands-on.md)), and then this project's own U-Boot in the SPI flash, which
      saves the UEFI's 10 s and is the way for boards that have nothing there.
- [x] **macOS's picture directly on the display,** without the kernel's copy of it (27 December, [performance.md](performance.md)). Left:
  - [ ] The main project's displays have the same copy. What of this is of use there: WindowServer's two switches
  - [ ] The pointer as a layer of the display controller: 0.1 ms less for each picture
- [x] **A check of what the desktop looks like:** login window, desktop, windows in front and behind, and Mission Control against pictures that were
      right, apart from the clock and the weather (28 December). It finds the missing corner of the user's picture and the black windows that
      all tests had passed. It takes its pictures from a KVM, so it is not in this repository

## Together with ProjectMalum

- [x] **The changes that help every board, apart from those for the RK3588** (28 December): each on a branch of its own on top of the original's main,
      without any driver of the RK3588. Tested there with the project's checks, and on the Orange Pi as part of this branch; not on a Raspberry Pi.
      This branch keeps them too, as it needs them.
  - `general/faster-instruction-emulation`, five commits: `LDRAA`, `LDAPUR`, `STLUR`, `EOR3`, `BCAX`, `CFINV`, `RMIF`, and `FRINT32Z` in JavaScript
  - `general/frint32z-in-javascript`, [#66](https://github.com/Cam396/ProjectMalum/pull/66): `FRINT32Z` by itself on the main project's new folders, without the veneers, as Cam396 asked in #64. **Merged on 29 December**
  - `general/nvram-boot-disk`: NVRAM variables were only saved at shutdown when macOS is on APFS
  - `general/sound-late-writes`: Safari's long writes counted as late
  - `general/qemu-boot`: `boot_vma2_qemu.py` runs again
  - [x] Licences: only this project's own code, MIT ([licensing.md](licensing.md))
  - [ ] **A run on a Raspberry Pi 5.** Here the same code runs on the Orange Pi, a kernel for the Pi builds with `faster-instruction-emulation`, and its part in the
        exception vector starts macOS in QEMU up to the shell. The rest needs somebody with a Pi
  - [ ] The main project's NVMe driver tells macOS that a request may be as large as one command of the drive. On a drive that takes 128 KiB, macOS then
        reads 1 MiB in eight steps, one after the other: 447 MB/s instead of 1200 on the Orange Pi, where this branch leaves the limits out. Whether
        a Raspberry Pi 5 with such a drive has the same (not measured); not offered yet
  - [ ] Offered to ProjectMalum on 28 December: [#63](https://github.com/Cam396/ProjectMalum/pull/63) (NVRAM) and
        [#64](https://github.com/Cam396/ProjectMalum/pull/64) (instructions). `general/qemu-boot` and `general/sound-late-writes` follow when these two
        have an answer, so that it is not too much at once
  - [ ] Still mixed with changes for the RK3588: the older USB driver's second try for a device that does not answer, and its look for an error of the
        controller (`xhci_rp1.cpp`); two network ports (`eth_registry.cpp`)
- [ ] **Match what Cam396 would like.** The original project plans to reorganize the repository so that several boards share the common code,
      and in [issue 60](https://github.com/Cam396/ProjectMalum/issues/60) names the direction: the code of a board split out, as in the Orange
      Pi 5 port of MicahBird. What counts for a contribution there: that it ran on the real board, and where the code and the details of the
      registers come from. Compared on 27 December: that port has one interface for each device and a file for each board behind it
      (`nvme_port_bcm2712.hpp` and `nvme_port_rk3588.hpp`, `xhci_board_*.cpp`, `board_*.py`), and the shared driver knows no board. Here most of the
      RK3588 is in files of its own, too (`malum-kext/*_rk3588.*`, `boards/rk3588-common/`), but shared files ask which board it is: `nvme_bcm2712.cpp`,
      `xhci_rp1.cpp`, `apple_usb.cpp`, `eth_registry.cpp`, `hdmi_audio_engine.cpp`, `malum_pack.py`, `malum_el2.c`. NVMe first, along that interface.
- [ ] **Everything in MIT code. The owner lifted the hold for the video decoder on 29 December; the rest is still ON HOLD.**
  - [ ] **Handover documents for another AI session, which rewrites what [licensing.md](licensing.md) lists without having seen it:** [clean-room/](clean-room/README.md) has the rules and
        one task for each part
    - [x] The video decoder: [written, tried and compared](clean-room/video-decoder.md) (29 December)
    - [x] The AV1 decoder and the 2D engine: [written, tried and compared](clean-room/av1-and-2d-engine.md) (29 December)
    - [ ] HDMI sound: [task](clean-room/sound.md) written, and delivered by the writer. It works on the board (all three rates, 4.5 minutes under load, the monitor replugged) but for one
          read of a register that can only be written, which stops the kernel. The writer changes that (29 December)
    - [ ] Tasks to be written: the headphone jack, power-off, USB-C. Others write new ones for the main project: kuudori the GPU's power, HDMI and the clock chip, 0x6e3078 the network
          ([#98](https://github.com/Cam396/ProjectMalum/pull/98), the same chip as here) and the fan
  - [ ] **The video decoder for the main project,** as Cam396 said in #57 on 29 December: MPP may be fetched as Mesa is, if its licence text and notices get next to the plug-in on the disk and into `THIRD_PARTY_NOTICES.md`.
        Needs there first: RAM above 4 GiB and more cores on the Orange Pi 5 Plus, and the display. The owner keeps the clean-room session's log
    - [x] Part 1, power, clocks and memory unit with the clean-room notes: [#113](https://github.com/Cam396/ProjectMalum/pull/113), merged on 29 December
    - [ ] Part 2, the driver that starts the jobs: H.264, HEVC and VP9. Its parts without macOS are ready and tested here (`rk3588_vdec_jobs.hpp`, `rk3588_vdec_space.hpp`). AV1 and the 2D engine
          can follow, as their power is clean-room now too. **Needs an accelerator service
          in `main`:** macOS decodes in a process whose sandbox opens nothing else. That is in kuudori's GPU driver
          Cam396 in #113: the first lines of the file with SPDX MIT, Rockchip's copyright and what came from it; an entry in `THIRD_PARTY_NOTICES.md` with repository, path, full commit and
          copyright line; the line for 2020 in `rockchip.txt`; the same for every other file. Checked on 29 December: all of Rockchip's `drivers/video/rockchip/mpp/` is "GPL-2.0+ or MIT",
          copyright 2019 (Fuzhou Rockchip), 2020 (`mpp_rkvdec2.c`) and 2021 (`mpp_rkvdec2.h`, `mpp_rkvdec2_link.*`, `mpp_av1dec.c`), at commit `77168c8d5ab82399f65a80e9f807b50ba37cf483`
    - [ ] Part 3, VideoToolbox. The licence texts are in the bundle now (29 December)
  - [x] The Metal driver for programs does not go into the main project (Cam396, same place). A Mali part behind its `MalumV3DMetal.m` does, after they have split off the shared part: do not start on that before.
    - [x] [What a Mali needs from the shared part](mali-comparison.md#what-a-mali-needs-from-the-shared-metal-driver), for Cam396 (29 December)
  - [ ] **Mali graphics.** [Compared with kuudori's](mali-comparison.md) (29 December): theirs is the base for the main project, and kuudori does the GPU's kernel driver and HDMI there. Left for this port:
    - [ ] Offer the changes to Mesa that both need (0015, 0010, 0018, 0014, 0008), when kuudori's part is in
    - [ ] Compare the two schedulers on a board: one client's fault, two programs at once, WindowServer beside a game
    - [ ] **Bring that driver to the level of the one here, for games and the desktop, and take this fork over to it.** The owner's wish of 29 December. [The plan](graphics-plan.md)
  - Fine: datasheets and the TRM, own measurements, code under MIT or BSD with its notice, and Linux files that are "GPL-2.0 or MIT", as
    some of Panthor's, under MIT. Patches for U-Boot can stay GPL, apart, if nothing of them gets into Malum's own code
  - Not fine: code, tables or sequences of steps copied or translated from GPL drivers of Linux or U-Boot, whatever the header says
  - Where Linux is the only source: one person reads the driver and describes in own words what the hardware needs, and somebody who has
    not read it writes the code from that. The description and who did what go into the repository. The three RK3588 ports
    can do this for each other. The assistant that wrote the drivers here has read their sources, so it can describe, not write
  - [ ] The Metal driver for programs: move this port's code out of the patch into files of its own, under MIT, so that only the calls stay under
        the APSL ([why](licensing.md)). That is moving code and no rewrite, but waits with the rest
  - [x] Which files are concerned: [licensing.md](licensing.md) (28 December). Twelve parts need a clean-room version, six a source that may be used, and
        two questions are for Cam396: the Metal driver for programs, as it changes files under Apple's licence, and Rockchip's MPP, half of it Apache-2.0 only
- [ ] **Get ready for the original project's new order,** as Cam396 [announced it on 27 December](https://github.com/Cam396/ProjectMalum/pull/57#issuecomment-8129637764):
      shared code in one place, drivers of a chip in another, and a board picks the drivers it needs. The RK3588 is to be the first chip added
      that way, as experimental, and who has a board does the testing.
  - [ ] No rebase and no moving of files until Cam396 says which files went where; then small contributions, one driver each
- [ ] **A third port to an RK3588: the Orange Pi 5 by kuudori** ([comment](https://github.com/Cam396/ProjectMalum/pull/57#issuecomment-8128032016)
      of 27 December). It takes the core policy, clock chip, power-off and watchdog from here and adds NVMe on `pcie@fe190000`, the RK3588's own
      Ethernet (GMAC1 with a YT8531) and the USB 3.0 PHY's second port. The branch is not public yet. Of use here:
  - [ ] Its GMAC driver, for boards without the RTL8125, and its NVMe for the other PCIe controller, when the branch is there
  - Its other hint, that `fips_mode` did not reach the EL1 shim, does not apply: the kernel's log says
    `corecrypto pages: rewrite (malum_pacrw=1 fips_mode=0x4)` here
- [ ] **Take over from [Pectin](https://github.com/Cosmo/pectin),** the sister project for the Raspberry Pi 5 by Cosmo (MIT), read on 27 December:
  - [ ] its drivers lie in the place of Xsan in the kernel, and no longer in FairPlay's (`8090fa5`)
  - [x] Invert Colors, contrast and the colour filters of Accessibility (`2aef36e`, `2f9a18b`, `bc4962e`), here in the display controller; Night Shift: above
  - [ ] the monotonic clock goes on after a power loss (`37eaf8b`); without it macOS once showed 2029 there
  - [ ] raw reads and writes of any size (`4df8cad`), sound with 5.1 channels and volume keys over HDMI (`d97d442`, `8a4f7f6`)
  - [ ] textures in ETC2, ASTC and PVRTC in Metal (`6932d9a`): compare with what this driver offers
  - What could be of use there: Mesa patches aside, all that is in the EL1 shim here, as its processor is the same

## Radxa ROCK 5B+

The second board. Nothing of it has been tried; what follows is from the boards' device trees in U-Boot v2026.10 (`rk3588-rock-5b-plus.dts`
against `rk3588-orangepi-5-plus.dts`). First steps at the board: [hands-on.md](hands-on.md).

The same as on the Orange Pi 5 Plus, so it should work as it is: serial console, network port (the controller of the Orange Pi's first
one), clock chip, SD slot, first HDMI output, power chip RK806 with the GPU's supply, video decoder.

- [ ] U-Boot: `rock5b-rk3588_defconfig`, which knows the 5B+ by its LPDDR5 and takes its device tree. This project's patches change
      `rk3588-orangepi-5-plus-u-boot.dtsi`: the same for this board. Then the addresses that U-Boot gives the NVMe drive and the network
- [ ] `boards/rk3588-common/rock_5b_plus.sh` beside `orangepi_5_plus.sh`, and the board's name in `rk3588_boot_data.py`
- [ ] Two M.2 slots for SSDs with two lanes each (`pcie3x4`, `pcie3x2`), where the Orange Pi has one with four: macOS needs the address of
      the one that is used
- [ ] Clocks and voltages of processor, L3 cache and GPU (`rkcpu`): start with U-Boot's, raise them only after a look at this board's supplies
- [ ] Fan at PWM 1: `malum_fan_pwm=0xfd8b0010`
- [ ] Sound chip ES8316 at the jack, not ES8388: `malum_jack` and `malum_mic` stay off until it has a driver
- [ ] USB: which controller is at which port, the switches for their 5 V (GPIO 1 A1 for the ports), and USB-C with the FUSB302
- [ ] Wi-Fi at `pcie2x1l0`: no driver, as on the Orange Pi
- [ ] The memory's size, for the layout below and above 4 GiB
- [ ] [0x6e3078's port](https://github.com/0x6e3078/ProjectMalum/tree/%2Bfeat/rk3588-bringup) runs on the ROCK 5B without the plus, which shares
      most of this: compare before measuring anything anew
- [ ] If the original project reorganizes its boards first ([#57](https://github.com/Cam396/ProjectMalum/pull/57)), do this in its new layout

## Known faults

- [ ] The first minute and a half after logging in is slow while macOS starts its services: Doom 3 has 49 pictures a second in the first
      half minute, 57 in the second, and its full 94 after that.
- [ ] LibreOffice Calc is slow to finish a cell, 0.2 s. It loads the pictures of its sidebar again each time and asks macOS about
      every folder on the way there, 24 us for each question whether the user may read, write and open it.
- [ ] Two programs that both need more than the GPU's largest tiler heap can lose jobs after 5 s ([drm-mali](../../malum-metal/drm-mali/README.md)).
- [ ] The driver knows AppKit's finished OpenGL picture by an offset in macOS 26B131. In another version OpenGL programs wait for each
      picture again ([programs](../../malum-metal/programs/README.md)).
- [ ] `test_install_cli`, `test_nvme_irq` and `test_nvme_qemu`, all from the original project, can fail on a busy computer and pass on a
      quiet one.

## Not there yet

- [ ] The other way round, memory below 4 GiB that the GPU does not need for macOS: the kernel takes one piece of memory only
- [ ] What the GPU has borrowed does not count for the program that uses it, in Activity Monitor for example
- [ ] Metal: arrays of more than 32 textures in an argument buffer, as engines with "bindless" textures have them
- [ ] The second HDMI output, the HDMI input, DisplayPort over USB-C
- [ ] The SD card: writing (`malum_sd_rw=1`, not tried), cards put in or pulled out while macOS runs, DMA (reading keeps one core busy), UHS speeds
- [ ] eMMC, Wi-Fi in the M.2 slot for it, the 40-pin header, speaker, infrared, power button, LED
- [ ] The NPU, and the chip's encoders for H.264 and HEVC
- [ ] Video: use the decoder's second core ([limits](../../malum-video/README.md#limits))
- [ ] More than 340 MHz of pixel clock: 4K at 60 Hz
- [ ] `install.sh` leaves out [malum_usb2d](../../malum-usb2/README.md), which the USB 2 ports need

## Not tested

- [ ] The first start of a new drive on the board, after [HOWTO.md](HOWTO.md): so far in QEMU only
- [ ] NVMe: writes from odd addresses, and a drive that fails
- [ ] Rosetta 2, an Apple Account, Apple's updates
- [ ] Running for longer than a few hours
