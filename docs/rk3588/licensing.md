# Licences and origins of the RK3588 port

ProjectMalum takes only code that is MIT or clean-room
([Cam396, 27 December 2026](https://github.com/Cam396/ProjectMalum/pull/57#issuecomment-8130815217)). This page sorts what this port adds by that
rule, as of 28 December 2026. It is a technical reading and not legal advice. **The video decoder is done:** its power, clocks, reset and memory unit are
a clean-room version since 29 December 2026 ([clean-room/](clean-room/README.md)). The rest waits for the owner's word.

How it was checked: the files' headers, a search of the log of the work for foreign sources that were opened, the licence line of each of
these sources, and for some of them a comparison of the values. That showed sources that the headers did not name, and manuals that they named and nobody
had opened; these headers are corrected. Addresses and bits are facts, but where a table or an order of steps was read in
a GPL driver, this list counts the file as derived from it.

## 1. Does not comply: needs a clean-room version

Values and steps were read in GPL drivers of Linux or U-Boot. Some of these files say "MIT" in their first line: that is what they are meant to become,
and it does not hold until they are rewritten.

| File | What it does | Read in (all GPL-2.0) |
|---|---|---|
| `malum-kext/eth_rtl8125.cpp`, `eth_checksum.hpp` | Network: start of the chip, registers, descriptors. The side towards macOS is this project's own | U-Boot `rtl8169.c`; Linux `r8169_main.c`, `pcie-dw-rockchip.c` |
| `malum-kext/hdmi_audio_rk3588.cpp` | Sound over HDMI | `rockchip_i2s_tdm.c`, `clk-rk3588.c`, `dw-hdmi-qp.c` and `.h` |
| `malum-kext/i2s_out_rk3588.hpp` | The I2S controllers | `rockchip_i2s_tdm.c` and `.h` |
| `malum-kext/jack_rk3588.cpp` | Headphones and microphone: the codec's settings, power, clocks | `es8328.c`, `pm-domains.c`, `clk-rk3588.c` |
| `malum-kext/i2c_rk3588.hpp` | I2C | `i2c-rk3x.c` |
| `malum-kext/hdmi_rk3588.cpp` | Monitor plugged in, and its EDID | `dw-hdmi-qp.c`, `dw_hdmi_qp-rockchip.c`, `pinctrl-rockchip.c` |
| `malum-kext/fan_rk3588.hpp`, `fan_rk3588.cpp` | Temperature and fan. The table is the one that Cam396 named in another port | `rockchip_thermal.c`, `pwm-rockchip.c` |
| `malum-kext/usb_c_rk3588.cpp` | USB-C: the lanes for a turned plug | `phy-rockchip-usbdp.c`, `rst-rk3588.c`, `dwc3/core.h` |
| `malum-xlate/rk806_off.h` | Switching the board off | `rk8xx-core.c`, `rk8xx-spi.c`, `rk808.h`; U-Boot `rk_spi.h` |
| `malum-kext/mali_supply_rk3588.cpp` | The GPU's power and clock | Ken-u's `Mali.cpp`, which names Rockchip's `pm_domains.c` for this part; `clk-rk3588.c` |

These files have about 2,800 lines, with much in them that is this project's own. Their tests hold the same values and go with them.

## 2. In doubt: needs a source that may be used, or a clean-room version

| File | What is in doubt |
|---|---|
| `malum-kext/display_rk3588.cpp` | The addresses of the registers are from `rockchip_drm_vop2.h` and `rockchip_vop2_reg.c`, both GPL. What it does with them is its own |
| `malum-kext/pl330_ring.hpp` | Written with Linux' `pl330.c` at hand. All of it should be in Arm's manual (DDI 0424), which was not opened. `rockchip_pll_hz()` is the formula of `clk-pll.c` |
| `malum-kext/av1_rk3588.cpp`, `rga_rk3588.cpp`: power and reset | The registers are from the manual, and no GPL driver was opened for them. But the order of steps follows this port's older `vdec_rk3588.cpp`, which had it from GPL drivers. [Task for a clean-room version](clean-room/av1-and-2d-engine.md) |
| `malum-kext/rtc_rk3588.cpp` | The gates of three clocks, from `clk-rk3588.c` |
| `malum-xlate/malum_el2.c`: `MALUM_MON_DEBUG_PA` | A tool for debugging that reads another core's position, after Rockchip's `rockchip_debug.c`. Arm's architecture manual describes these registers |
| `malum-kext/rtc_hym8563.hpp`, `usb_c_port.hpp` | Written from general knowledge of the chips (NXP PCF8563, onsemi FUSB302B). To be compared with the data sheets |

The RK3588's manual (TRM V1.0 of 2022) has been open for three things so far, on 29 December: the display controller's colour table (`display_colors.hpp`
and the registers for it in `display_rk3588.cpp`), `rga_rk3588.cpp`, the 2D engine,
and the registers of the AV1 decoder's power, clocks and reset (`av1_rk3588.cpp`). For the steps of the last two see the table. The display controller's other registers are in it as well, and should have many of those of parts 1 and 2:
what can be taken from it needs no clean-room.

## 3. Not MIT, but with a licence of its own

| What | Licence | |
|---|---|---|
| `malum-metal/programs/dtv-metal.patch`: the Metal driver for all programs | APSL-2.0 | **Does not comply.** It changes DarwinTV's `DtvMetalDevice.m`, which a script fetches, with about 4,800 lines of this port. These lines by themselves may be used under MIT as well. Ways out: HakiOS and DarwinTV give it out under MIT, a driver on top of this project's `MalumV3DMetal.m`, or it stays outside, fetched as now. A question for Cam396 |
| `malum-kext/mali_*` (but `mali_supply_rk3588.cpp`), `malum-metal/drm-mali/malum_drm_mali.c`, `mali_selftest.c` | BSD-2-Clause-Patent | After Ken-u's driver, and after Panthor, which is "GPL-2.0 or MIT" and used under MIT here. Complies with both notices kept |
| `malum-kext/vop_scale.hpp` | MIT | After `rockchip_drm_vop2.c`, "GPL-2.0+ or MIT". Complies with the notice |
| `malum-kext/vdec_rk3588.cpp`, the decoder's own registers | MIT | After Rockchip's `mpp_rkvdec2.c`, "GPL-2.0+ or MIT". Complies with the notice |
| `malum-kext/av1_rk3588.cpp`, starting a job and its end; `kAv1Buffers` in `malum-video/mpp_malum.c` | MIT | After Rockchip's `mpp_av1dec.c`, "GPL-2.0+ or MIT". Complies with the notice |
| `malum-kext/av1_rk3588.cpp`, the IOMMU's registers; `VeriSiliconEntries` in `vdec_mmu.hpp` | MIT | After VeriSilicon's `hantro_mmu.c` and `hantrommu.h` of 2021, whose notice gives the choice between MIT and GPL ([copy](https://github.com/XUANTIE-RV/vpu-vc8000d-kernel/tree/master/linux/subsys_driver)). Linux's drivers for this IOMMU are GPL only, and were not opened. Complies with the notice |
| `malum-kext/scmi_rk3588.hpp` | BSD-3-Clause | After TF-A's `scmi-msg`. Complies with the notice |
| Rockchip's MPP, which `malum-video/build_mpp.sh` fetches, and `mpp-macos.patch` for it | Apache-2.0; about half of the files also MIT | The patch changes one file that is Apache-2.0 only (`h264d_init.c`). **Fine for `main`** ([Cam396, 29 December 2026](https://github.com/Cam396/ProjectMalum/pull/57)), if its licence and notices lie next to the plug-in on the disk and in `THIRD_PARTY_NOTICES.md` |
| `malum-video/vt_decoder_spi.h` | BSD-2-Clause | From WebKit. Complies |
| `boards/rk3588-common/u-boot/*.patch` | GPL-2.0-only | Patches for U-Boot, which may stay GPL as long as they stay apart |
| `malum-metal/rwa/patches/`, `drm-mali/mesa-patches/` | MIT | For Mesa and HakiOS' shader reader. Complies |

**Does a patch that is applied while building make these changes MIT?** Not by itself.

- APSL-2.0: section 1.6 counts as a modification every addition to a file with covered code, and every new file with any part of it. The patch
  quotes about 2,950 lines of the original, and what it adds goes into those files. What helps: this port's code in files of its own, under MIT, and a patch
  that only calls them. Section 4 allows that ("Larger Work"). The calls and the original stay APSL
- Apache-2.0: section 4 lets everybody choose the terms for their own changes. So the 14 lines that `mpp-macos.patch` adds are MIT, and the 53 lines that it
  quotes keep MPP's licences

## 4. MIT, this port's own

The owner's rule (28 December 2026): what is this port's own is MIT. That is everything else: starting the kernel (`boards/rk3588-common/`, `bringup/`, `malum-xlate/`), the display's side towards macOS (`iomfb_rk3588.cpp`, `accel_*`), Apple's
USB stack on these controllers, the cores, the clock at the start, the instructions that this processor lacks, `malum_gpud` and WindowServer's plug-in, the video
plug-in, and the tests of all of these. The driver for the USB 2 ports (`malum-usb2/`, `usb2_uapi.h`) was under BSD-2-Clause-Patent until then; no other
driver for EHCI or OHCI served as its source. Addresses and interrupts of devices are from Linux' device trees, which are "GPL-2.0+ or MIT". The SD card's driver is Sven
Guenther's, MIT.

## What follows from it

- What is in parts 1 and 2 stays out of every contribution to ProjectMalum. The branches `general/*` have none of it. Checked on 28 December: they change
  only this project's MIT files, and no foreign driver was opened for them
- Whoever read the GPL source can describe what the hardware needs, but not write the new code. The assistant that wrote these drivers has read all of
  them, so it can only write the descriptions. Sven Guenther and kuudori have boards with the same chip
- First to look at: the manual, for what needs no clean-room. For the network, OpenBSD's `if_rge.c` drives the same chip and is under the ISC licence, which asks for no more than MIT (to be confirmed with Cam396)
- Each new driver says in its first lines where its registers come from, and only what was really opened
