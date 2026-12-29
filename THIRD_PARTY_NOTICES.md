# Third-Party Notices and Attribution

Original tooling, build/verification scripts, and documentation authored in this lab repository are licensed under the MIT License (see `LICENSE`).
Derived patches and companion source forks preserve their respective upstream licenses, attribution, and pinned source commits below.

## Pectin graphics

The [pectin](https://github.com/Cosmo/pectin/tree/b428f5c76b7e488dc79ac4d1be0ee3519b90302e)
graphics sources, tests, GPU and HDMI drivers are copyright 2026 pectin contributors
under the [MIT license](licenses/pectin.txt). The same applies to every other file
whose header says it was ported from Pectin, at the commit it names (for example
the power button, NVMe host memory buffer, SD hot-plug, Wi-Fi and `tools/boot/`
ports). Ports into existing files that do not carry a header credit name the Pectin
commit in their commit message instead: the FairPlay text-crypter stub in
`malum-xlate/inject_el1_shim.py` and the `/product/util`, `machine-timeouts` and `/pram`
device-tree changes in `malum-xlate/malum_pack.py` (Pectin 967b21c). They include work derived from
[Cam396's original Project Malum](LICENSE).
The shared request definitions live in `malum-kext/v3d_jobs.h`.
The port adapts kernel interfaces, display mailbox handling, boot device tree and packaging
to Malum. It omits the HEVC provider and its kernel calls.

The V3D renderer, NIR options and compiler patches derive from Mesa 26.3.2.
See the [Mesa](licenses/mesa.txt), [Mesa runtime](licenses/mesa-runtime.txt)
and [LLVM and compiler-rt](licenses/llvm.txt) notices. These notices ship
inside the signed bundle. The fixed shader recipes and manifest come from the same
pectin revision. The bundled AIR headers were generated from pectin's Metal kernels
by [mip_air_gen.m](tests/graphics/mfcs/mip_air_gen.m).

### Generated AIR headers in `malum-air2v3d/runtime/`

`mfcs_copy_bytes_air.h`, `mfcs_fill_buffer_air.h`, `mfcs_mip_air.h`,
`mfcs_mip3d_air.h`, `mfcs_ycbcr_store_air.h`, `mfcs_ycbcr_load_air.h`,
`mfcs_decode_bc_air.h`, `mfcs_resolve_air.h`, `mfcs_texels_air.h` and
`mfcs_pvrtc_air.h` hold byte arrays of AIR (LLVM bitcode). They are compiled
output of this repository's own Metal sources: `mfcs_copy_bytes.metal`,
`mfcs_fill_buffer.metal` and `mfcs_mip.metal` (MIT, from pectin),
`mfcs_decode_bc.metal` and `mfcs_resolve.metal` (MIT, from pectin 0235b232),
`mfcs_texels.metal` (MIT, from pectin 6932d9a9, compiled into
`mfcs_texels_air.h` and `mfcs_pvrtc_air.h`) and `mfcs_ycbcr.metal` (MIT,
written for this repository). They are not Apple-authored shaders and contain
no Apple source code. Apple's Metal front end only did the compilation, through
`-[MTLFunction bitcodeData]` in [mip_air_gen.m](tests/graphics/mfcs/mip_air_gen.m).
They are under the same MIT terms as their sources.

To regenerate them, build the generator on an Apple silicon Mac and run it once
per header from the repository root:

```sh
xcrun clang -framework Foundation -framework Metal tests/graphics/mfcs/mip_air_gen.m -o build/mip_air_gen
build/mip_air_gen malum-air2v3d/runtime/mfcs_mip.metal malum-air2v3d/runtime/mfcs_mip_air.h
build/mip_air_gen malum-air2v3d/runtime/mfcs_mip.metal malum-air2v3d/runtime/mfcs_mip3d_air.h pectin_generate_mip3d MFCS_MIP3D
build/mip_air_gen malum-air2v3d/runtime/mfcs_fill_buffer.metal malum-air2v3d/runtime/mfcs_fill_buffer_air.h pectin_fill_buffer MFCS_FILL
build/mip_air_gen malum-air2v3d/runtime/mfcs_copy_bytes.metal malum-air2v3d/runtime/mfcs_copy_bytes_air.h pectin_copy_bytes MFCS_COPY
build/mip_air_gen malum-air2v3d/runtime/mfcs_ycbcr.metal malum-air2v3d/runtime/mfcs_ycbcr_store_air.h malum_store_ycbcr MFCS_YCC_STORE
build/mip_air_gen malum-air2v3d/runtime/mfcs_ycbcr.metal malum-air2v3d/runtime/mfcs_ycbcr_load_air.h malum_load_ycbcr MFCS_YCC_LOAD
build/mip_air_gen malum-air2v3d/runtime/mfcs_decode_bc.metal malum-air2v3d/runtime/mfcs_decode_bc_air.h pectin_decode_bc MFCS_DECODE
build/mip_air_gen malum-air2v3d/runtime/mfcs_resolve.metal malum-air2v3d/runtime/mfcs_resolve_air.h pectin_resolve MFCS_RESOLVE
build/mip_air_gen malum-air2v3d/runtime/mfcs_texels.metal malum-air2v3d/runtime/mfcs_texels_air.h pectin_texels MFCS_TEXELS
build/mip_air_gen malum-air2v3d/runtime/mfcs_texels.metal malum-air2v3d/runtime/mfcs_pvrtc_air.h pectin_decode_pvrtc MFCS_PVRTC
```

The bytes depend on the macOS Metal compiler version, so review the diff after a
macOS or Xcode update.

## ggml test kernels

`tests/pi/ggml_mma.metal` holds `kernel_mul_mv_mma_blk` from llama.cpp's ggml Metal backend
(copyright 2023-2026 The ggml authors, [MIT](tests/pi/ggml_mma.LICENSE)), cut down to compile on its own by
Jeff Geerling. It is a test input and is not part of any Malum binary.

## Pectin installer

The guided installer (`malum-install`, `malum-xlate/malum_install.py`, `install_drive.py`,
`install_media.py`, `apfs_xart.py`, `macos_account.py`, `config/cmdline.txt` and parts of
`build_nvme_image.py`) follows Pectin's drive preparation tools at
[Pectin 093ac1c](https://github.com/Cosmo/pectin/tree/093ac1ca17d12e8eb33db763c7900bfa6a80cdea)
through efaf062, copyright 2026 pectin
contributors under the [MIT license](licenses/pectin.txt), used with permission. The pinned
26B131 release digests and device tree hashes come from the same tools.

## Raw block access for the NVRAM store

`malum-kext/apple_block_raw.cpp` and `.hpp` come from
[Pectin pull request 22](https://github.com/Cosmo/pectin/pull/22) by Jeff Geerling, under the
[MIT license](licenses/pectin.txt). The NVRAM controller they serve is a port of Pectin 342ff47 by Cosmo,
who also suggested keeping NVRAM on the FAT partition. The store itself (`nvram_store.*`, `nvram_vars.hpp`,
`nvram_persist.*`) is Malum's own.

## NVMe MSI-X interrupt

`malum-kext/nvme_msix.hpp`, the MIP1 wiring in `rp1_msi.hpp` and `rp1_interrupts.hpp`, and the `/arm-io/nvme-msi`
node in `malum-xlate/malum_pack.py` are ported from
[Pectin b4afe8d](https://github.com/Cosmo/pectin/commit/b4afe8d39e1a793d5db9cbe1bb34adf363bde7c8) by Cosmo, under
the [MIT license](licenses/pectin.txt). Keeping the queues in write-combined memory (`malum_platform.hpp`,
`nvme_bcm2712.cpp`) follows
[Pectin 4174ba3](https://github.com/Cosmo/pectin/commit/4174ba3b) by Cosmo, under the same license.

## Pi 5 system counter

The EL3 armstub uses [Trusted Firmware-A v2.16.0](https://github.com/ARM-software/arm-trusted-firmware/tree/87cc230066271910096e025cf07376dba6c361d8)
with a Pi 5 counter calibration adapted from
[Pectin 0e524ef](https://github.com/Cosmo/pectin/tree/0e524ef320dfef59f156afc9498116176a9d281d/third_party/tf-a)
under the [MIT license](licenses/pectin.txt). The builder patches a temporary
source tree. Distribute `malum-24mhz-notices.txt` alongside `malum-24mhz.bin`.
It includes the [TF-A BSD-3-Clause license](malum-xlate/rpi5/tf-a.txt),
[runtime notices](malum-xlate/rpi5/tf-a-runtime.txt), [LLVM license](licenses/llvm.txt)
and both projects' MIT notices.

## Sven Guenther's RK3588 port

`malum-kext/dwmmc_rk3588.cpp`, `malum-kext/dwmmc_proto.hpp` and `tests/dwmmc_proto_driver.cpp` come from Sven Guenther's port of this project
to the Radxa ROCK 5B ([0x6e3078/ProjectMalum](https://github.com/0x6e3078/ProjectMalum), commit `9a80710`), under this project's MIT license.

## Linux and TF-A in the RK3588's drivers

Of files that are "GPL-2.0 or MIT", used under MIT:

- Panthor ([notice](malum-kext/rk3588-notices.txt)): what the Mali's firmware and driver share, page tables, tiler heaps and the order of groups, in
  `malum-kext/mali_*`, partly by way of Ken-u's driver (below)
- `rockchip_drm_vop2.c` ([notice](malum-kext/rk3588-notices.txt)): the calculation in `malum-kext/vop_scale.hpp`
- Rockchip's `mpp_rkvdec2.c` and `mpp_rkvdec2.h` ([notice](malum-kext/rk3588-notices.txt)): the registers of the decoder's core in
  `malum-kext/rk3588_vdec_jobs.hpp`
- Rockchip's `mpp_av1dec.c` ([notice](malum-kext/rk3588-notices.txt)): jobs of the AV1 decoder in `malum-kext/av1_rk3588.cpp`, and which registers
  hold addresses in `malum-video/mpp_malum.c`
- VeriSilicon's `hantro_mmu.c` and `hantrommu.h` ([notice](malum-kext/rk3588-notices.txt)): the AV1 decoder's IOMMU in `malum-kext/av1_rk3588.cpp`, and
  the form of its tables in `malum-kext/vdec_mmu.hpp`

`malum-kext/scmi_rk3588.hpp` follows TF-A's `drivers/scmi-msg`, copyright Arm Limited and Contributors and Linaro Limited, under the
[BSD-3-Clause license](malum-xlate/rpi5/tf-a.txt).

Some drivers have values and steps from files that are GPL-2.0 only. They are listed in [licensing.md](docs/rk3588/licensing.md), and are to be
written anew before anything of them goes into ProjectMalum.

## Rockchip MPP (fetched) and WebKit's declarations

[`malum-video/build_mpp.sh`](malum-video/build_mpp.sh) fetches Rockchip's
[MPP](https://github.com/rockchip-linux/mpp/tree/9b56348cc61393c84662e6d6dd78feae67773a36), Copyright Rockchip Electronics Co., Ltd., and builds
its decoders into `MalumVideoDecoder.bundle`. About half of its files are under `Apache-2.0`, the others under `Apache-2.0 OR MIT`.
`malum-video/mpp-macos.patch` changes one file of the first kind, `h264d_init.c`, and three of the second, which are used under MIT; what the patch
adds is MIT. The build puts the licences and the notices of all files that it used into the bundle
(`Contents/Resources/Licenses.txt`, by [`malum-video/bundle_licenses.py`](malum-video/bundle_licenses.py)), and they have to stay with it.

[`malum-video/vt_decoder_spi.h`](malum-video/vt_decoder_spi.h) follows declarations in WebKit (`CMBaseObjectSPI.h`,
`VTVideoDecoderSPI.h`), Copyright (C) 2018-2020 Apple Inc., under the 2-clause BSD licence in that file.

## Raspberry Pi icons

`malum-metal/types/MalumTypes.bundle/Contents/Resources/RaspberryPi5.icns` is a
render made for this project from Raspberry Pi's 3D model of the Raspberry Pi 5,
Copyright (c) 2026 Raspberry Pi Ltd, under the [MIT license](licenses/raspberry-pi.txt).
The other icons in that folder (`RaspberryPiCM5.icns`, `RaspberryPi500.icns` and
`RaspberryPi500Plus.icns`) are renders of our own models, built from Raspberry Pi's
published dimensions. The idea to pick one by board comes from
[Pectin](https://github.com/Cosmo/pectin) (MIT, by Cosmo).
Raspberry Pi is a trademark of Raspberry Pi Ltd.

## HakiOS / DarwinTV AIR front end (host tool, fetched)

[`malum-metal/air/build_air_host.sh`](malum-metal/air/build_air_host.sh) builds, on a
Linux host, the AIR-to-NIR front end of
[HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) as imported and ported to
Mesa 27 by [DarwinTV](https://github.com/elkir0/darwintv/tree/14c2b4894156ecd74c9a6cb4854db53e2a293688/tools/gpu/air).
It fetches `tools/gpu/air/` at the pinned commit
`14c2b4894156ecd74c9a6cb4854db53e2a293688` into a scratch tree. Those files are
`Copyright © 2026 HakiOS contributors` under the MIT license
(`SPDX-License-Identifier: MIT`) and keep their notices. They are not committed here
and are not part of the Pi 5's Metal plug-in. `malum-metal/air/airspec.c` is Malum's own (MIT).

DarwinTV's `tools/gpu/metal/` (`DtvMetalDevice.m`, `drawable.m`, `drawable.h`), from the same commit, is under the
Apple Public Source License 2.0 (`APSL-2.0`), copyright HakiOS and DarwinTV contributors.
[`malum-metal/programs/build_programs.sh`](malum-metal/programs/build_programs.sh) fetches it and applies
`malum-metal/programs/dtv-metal.patch`, which is under `APSL-2.0` too; the lines that it adds may by themselves be used under MIT as well. Whoever distributes the resulting
`MalumMaliMetal` has to offer its source, which is those files with the patch, under that license.

The experimental `malum-metal/rwa/` tree, which is outside the build, compiles the
same `tools/gpu/air/` files, including HakiOS's Metal-over-Gallium `air_metal.c`, into
`libmalum_rwa.a` and `malum_gpud`. `malum-metal/rwa/patches/0001-v3d-widen-half-outputs.txt`
modifies `air_metal.c` and stays under its MIT license. Anyone who distributes those
binaries must include the HakiOS MIT notice with them.

## Wi-Fi and Bluetooth firmware (not distributed)

Parts of the CYW43455 Wi-Fi drivers follow Linux's `brcmfmac`, copyright 2010-2014
Broadcom Corporation, under the [ISC license](licenses/broadcom-isc.txt): the core reset
and RAM-size steps in `malum-kext/cyw43455_firmware.cpp`, and the core reset, core
scan and RAM-size functions in `malum-kext/wifi_bcm43455.cpp`. Frame layouts and
command, event and structure numbers in the other `malum-kext/cyw43455_*` files are
published there too. Copies of a kernel image that contains the kext must carry this
notice.

The CYW43455 drivers need Infineon (Cypress) / Broadcom firmware. No firmware is in
this repository. `malum-install` downloads it to the user's machine from the
Raspberry Pi repositories below, at pinned commits and SHA-256s
(`malum-xlate/radio_firmware.py`), and writes it into that user's kernel image.
`--radio-firmware <dir>` takes the user's own copy and `--no-radio-firmware`
leaves it out.

- Wi-Fi: `brcmfmac43455-sdio.bin`, `.txt` (NVRAM) and `.clm_blob`.
  `malum_pack.py --wifi-firmware-dir <dir>` also puts them in an image. The
  `malum-wifi` tool of the older `en1` driver (`malum_wifi=legacy`) loads them from a
  directory on the running system.
- Bluetooth: `BCM4345C0.hcd`. `malum_pack.py --bt-hcd <file>` also puts it in an
  image.

Raspberry Pi OS ships these files in
[RPi-Distro/firmware-nonfree](https://github.com/RPi-Distro/firmware-nonfree)
(`debian/added-firmware/cypress` and `brcm`) and
[RPi-Distro/bluez-firmware](https://github.com/RPi-Distro/bluez-firmware)
(`broadcom/BCM4345C0.hcd`). Their redistribution terms are in those
packages' `debian/copyright` and licence files, and in
[linux-firmware](https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git)'s
`LICENCE.cypress` and `LICENCE.broadcom_bcm43xx`. The firmware is not covered by
this repository's MIT license. An installed drive, a base image from `malum-install`,
or a boot image packed with `--wifi-firmware-dir` or `--bt-hcd` contains the firmware,
so anyone who shares one must follow those terms.

## Companion Source Forks

1. **ravynOS / XNU / IOKit / Darwin (`src/ravynos`, branch `macos-bringup`)**
   - Upstream repository: `https://github.com/ravynsoft/ravynos.git`
   - Pinned base commit: `60aa4ff4b16a54ef8cc1a9ea656b8a827b3419b7` (`darwin`)
   - License: Apple Public Source License 2.0 (`APSL-2.0`) and component open-source licenses present in the upstream tree (`bsd/`, `osfmk/`, `iokit/`, `libkern/`, `Kernel/Extensions/`, `Developer/`).
   - Exported x86-64/ARM64 patches in `patches/` and `arm64/docs/` derived from this tree remain subject to those upstream component licenses.
   - `tools/prepare-mac-v80-backport.py` is a legacy x86-64 Monterey generator that is not used by the Pi 5 build. It embeds a header template and source fragments derived from XNU `security/mac_policy.h`, `mac_base.c` and `mac_internal.h` (Copyright Apple Inc., with FreeBSD TrustedBSD MAC Framework portions). The script and its output, `patches/monterey-mac-v80-initial.patch`, are under `APSL-2.0`, as its header states.

2. **ravynOS EFI Loader / EDK2 (`src/efiloader`, branch `macos-bringup`)**
   - Upstream repository: `https://github.com/ravynsoft/efiloader.git`
   - Pinned base commit: `05c194f2a59f582f0ffcf3c68bcd86a982de80c5` (`main`)
   - License: `BSD-2-Clause-Patent` (see `License.txt` in `src/efiloader`), with host unit tests (`MdeModulePkg/Application/Loader/tests/`) carrying SPDX/MIT notices where noted.
   - Restored Python build tools (`BaseTools/Source/Python/build/{__init__.py,build.py,buildoptions.py,BuildReport.py}`) were sourced from `https://github.com/tianocore/edk2` tag `edk2-stable202602` under EDK2's `BSD-2-Clause-Patent` license; exact git blob SHAs are recorded in `src/efiloader/BaseTools/Source/Python/build/EDK2_PROVENANCE.json` (copied from `logs/edk2-build-source.json`).
   - Exported `patches/efiloader-vmware.patch` remains subject to the upstream EFI loader / EDK2 license.

## Upstream Patches Exported in This Repository

3. **QEMU (`arm64/docs/qemu-*.patch`, including `arm64/docs/qemu-pi5-core-recovery-disk.patch`)**
   - Upstream repository: `https://github.com/qemu/qemu.git`
   - Pinned base commit: `4fc49f46dc95d4a27de2509e7fceb2931e91faeb` (`Update version for 11.1.2 release`)
   - License: GNU General Public License, version 2 or later (`GPL-2.0-or-later`) / QEMU `COPYING` (`GPL-2.0`). Specifically:
     - `hw/arm/virt.c` (Copyright Linaro Limited): GNU General Public License, version 2 or later (`GPL-2.0-or-later`).
     - `hw/display/ramfb.c` (Copyright Red Hat, Inc. 2017, Gerd Hoffmann): GNU GPL, version 2 or later (`GPL-2.0-or-later`).
     - `hw/display/ramfb-standalone.c` and `include/hw/display/ramfb.h`: governed by QEMU's top-level `COPYING` (`GPL-2.0`).

4. **hfsprogs (`arm64/docs/hfsprogs-host-source.patch`)**
   - Upstream repository: `https://github.com/Artoria2e5/hfsprogs.git` (derived from Apple `diskdev_cmds-332.14` and Debian/Gentoo patches)
   - Pinned base commit: `8caed30fc3609537ecf5f5ebcccf10509ac7d8f2` (`Update README`)
   - License: Apple Public Source License Version 2.0 (`APSL-2.0`, per `debian/copyright`; Copyright Apple Computer Inc.).
   - `arm64/docs/hfsprogs-host-source.patch` is tracked in this repository under `APSL-2.0`, while the full `arm64/src/hfsprogs/` source checkout remains excluded locally.

## Local-Only Excluded Checkouts & Proprietary Assets

5. **Untracked Third-Party Checkouts & Apple Media (Kept Local Only)**
   - The full source/vendor checkouts under `arm64/src/` (`corecrypto-apple`, `hfsprogs`, `libdmg-hfsplus`, `libtomcrypt`, `lzfse-apple`) and `tools/vendor/` (`ipsw`, `neoaa`), as well as `arm64/tools/qemu-source/`, are kept locally outside Git history under their own upstream licenses (`arm64/docs/libdmg-hfsplus-host-source.patch` and `arm64/docs/libtomcrypt-host-source.patch` are 0-byte placeholders).
   - All compiled probe binaries (`build/*probe*`), generated kernels, disk images (`*.raw`, `*.img`, `*.vmdk`, `*.qcow2`), and extracted/downloaded Apple macOS media (Catalina `19H2`, Monterey `21H1320`, Big Sur `20G165` IPSW/DMG/kexts/dyld caches) are strictly excluded from Git and remain governed locally by Apple's macOS Software License Agreements.

6. **Mesa 3D Graphics Library (`malum-metal/v3d_packet_v71_pack.h`, `malum-metal/cle/v3d_packet_helpers.h`, and `malum-air2v3d` Broadcom V3D/NIR backend linkage)**
   - Upstream repository: `https://gitlab.freedesktop.org/mesa/mesa`
   - License: MIT License (Copyright Broadcom / Intel / Mesa contributors).
   - Generated V3D 7.1 CLE packet packing headers (`v3d_packet_v71_pack.h`, `v3d_packet_helpers.h`) and offline QPU shader generation (`malum-metal/shaders/compile.cpp`, `malum-air2v3d`) use Mesa's MIT-licensed Broadcom V3D 7.1 compiler and CLE definitions.

7. **Ken-u/Mali and Ken-u/MaliMetal (`malum-kext/mali_rk3588.cpp` and the files split off from it, `mali_memory.*`, `mali_pool.*`, `mali_service.cpp`, `mali_state.hpp`, `mali_regs.hpp`, `mali_supply_rk3588.cpp`, `mali_uapi.h`; `malum-metal/drm-mali/malum_drm_mali.c`, `mali_selftest.c`)**
   - Upstream repositories: `https://github.com/Ken-u/Mali`, `https://github.com/Ken-u/MaliMetal`
   - Ported from `Mali.cpp` and `mali_uapi.h` of Mali at commit `7167b67`: the power-up, firmware, page table and command stream sequences, the interface and the self-test programs. `malum_drm_mali.c` is derived from `darwin-drm/drm_darwin.c` of MaliMetal at commit `ed4d549`.
   - License: `BSD-2-Clause-Patent`:

     Copyright (c) 2026, Ken-u. All rights reserved.

     SPDX-License-Identifier: BSD-2-Clause-Patent

     Redistribution and use in source and binary forms, with or without
     modification, are permitted provided that the following conditions are met:

     1. Redistributions of source code must retain the above copyright notice,
        this list of conditions and the following disclaimer.

     2. Redistributions in binary form must reproduce the above copyright notice,
        this list of conditions and the following disclaimer in the documentation
        and/or other materials provided with the distribution.

     Subject to the terms and conditions of this license, each copyright holder
     and contributor hereby grants to those receiving rights under this license
     a perpetual, worldwide, non-exclusive, no-charge, royalty-free, irrevocable
     (except for failure to satisfy the conditions of this license) patent
     license to make, have made, use, offer to sell, sell, import, and otherwise
     transfer this software, where such license applies only to those patent
     claims, already acquired or hereafter acquired, licensable by such copyright
     holder or contributor that are necessarily infringed by:

     (a) their Contribution(s) (the licensed copyrights of copyright holders and
         non-copyrightable additions of contributors, in source or binary form)
         alone; or

     (b) combination of their Contribution(s) with the work of authorship to
         which such Contribution(s) was added by such copyright holder or
         contributor, if, at the time the Contribution is added, such addition
         causes such combination to be necessarily infringed. The patent license
         shall not apply to any other combinations which include the
         Contribution.

     Except as expressly stated above, no rights or licenses from any copyright
     holder or contributor is granted under this license, whether expressly, by
     implication, estoppel or otherwise.

     DISCLAIMER

     THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
     AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
     IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
     ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE
     LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
     CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
     SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
     INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
     CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
     ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
     POSSIBILITY OF SUCH DAMAGE.

## License map for scanners

[`REUSE.toml`](REUSE.toml) records the license of every tracked file that is not
MIT, in the [REUSE](https://reuse.software/spec-3.3/) format, so that license
scanners can tell those files apart from the MIT sources. Its entries use
`precedence = "override"`, so the license and copyright notices quoted inside a
patch's context lines do not change the result. Summary:

| Files | SPDX license expression |
|---|---|
| `patches/*.patch`, `arm64/docs/*.patch` (ravynOS / XNU / Apple kexts / plktool / hfs / `kcdata.py`), unless listed below | `APSL-2.0` |
| `patches/ravynos-drivers-build.patch` | `APSL-2.0 AND APSL-1.1` |
| `patches/ravynos-macos-bringup-xnu.patch` | `APSL-2.0 AND APSL-1.1 AND MIT` |
| `patches/shared-region-fixes-and-attribution.patch` | `APSL-2.0 AND MIT` |
| `arm64/docs/qemu-pi5-core.patch`, `arm64/docs/qemu-recovery-pl050.patch` | `GPL-2.0-or-later` |
| `arm64/docs/qemu-pi5-ramfb.patch`, `arm64/docs/qemu-pi5-core-recovery-disk.patch` | `GPL-2.0-or-later AND GPL-2.0-only` |
| `arm64/docs/hfsprogs-host-source.patch` | `APSL-2.0` |
| `patches/efi-native-nvram-20261025.patch` | `BSD-2-Clause-Patent` |
| `patches/efiloader-vmware.patch` | `BSD-2-Clause-Patent AND MIT` |
| Patches to this repository's own probe kext and tools, and the two empty host-source placeholders | `MIT` |
| `tools/prepare-mac-v80-backport.py` | `APSL-2.0` |
| `malum-metal/mesa/patches/*.patch`, `malum-metal/drm-xnu/mesa-patches/*.patch` (Mesa, applied at build time) | `MIT` |
| `malum-metal/rwa/patches/*.patch`, `malum-metal/drm-mali/mesa-patches/*.patch` (Mesa, applied at build time) | `MIT` |
| `malum-video/mpp-macos.patch` (Rockchip MPP, applied at build time) | `Apache-2.0 AND MIT` |
| `boards/rk3588-common/u-boot/*.patch` (U-Boot, applied at build time) | `GPL-2.0-only` |
| `malum-xlate/rpi5/syscnt.patch` (TF-A, applied at build time) | `BSD-3-Clause AND MIT` |
| `malum-metal/types/MalumTypes.bundle/Contents/Resources/RaspberryPi5.icns` (render from Raspberry Pi 5 3D model) | `MIT` |

Of these, only the Mesa and TF-A patches feed a Pi 5 build. The rest are legacy
x86-64 and QEMU bring-up records.

Files with their own `SPDX-License-Identifier` header, such as
`malum-xlate/rpi5/rpi5_setup.c` (`BSD-3-Clause AND MIT`), keep it. Everything else
is MIT under `LICENSE`. The repository does not carry a `LICENSES/` directory, so it
is not yet fully REUSE-compliant. `tests/test_bundle_licenses.py` checks that `REUSE.toml`
covers every tracked patch and names only files that exist.

## Photos of the Radxa ROCK 5B+

`docs/rk3588/images/rock-5b-plus-front.webp` and `rock-5b-plus-back.webp` are made from pictures in "Radxa-docs", copyright 2026 Radxa Computer
(Shenzhen) Co., Ltd., [docs.radxa.com](https://docs.radxa.com/en/rock5/rock5b/getting-started/introduction), under
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Radxa's labels were taken out and this project's put in. The labelled pictures are under the same licence.
