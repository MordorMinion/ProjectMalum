# Third-Party Notices and Attribution

Original tooling, build/verification scripts, and documentation authored in this lab repository are licensed under the MIT License (see `LICENSE`).
Derived patches and companion source forks preserve their respective upstream licenses, attribution, and pinned source commits below.

## Companion Source Forks

1. **ravynOS / XNU / IOKit / Darwin (`src/ravynos`, branch `macos-bringup`)**
   - Upstream repository: `https://github.com/ravynsoft/ravynos.git`
   - Pinned base commit: `60aa4ff4b16a54ef8cc1a9ea656b8a827b3419b7` (`darwin`)
   - License: Apple Public Source License 2.0 (`APSL-2.0`) and component open-source licenses present in the upstream tree (`bsd/`, `osfmk/`, `iokit/`, `libkern/`, `Kernel/Extensions/`, `Developer/`).
   - Exported x86-64/ARM64 patches in `patches/` and `arm64/docs/` derived from this tree remain subject to those upstream component licenses.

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
   - Generated V3D 7.1 CLE packet packing headers (`v3d_packet_v71_pack.h`, `v3d_packet_helpers.h`) and offline QPU shader generation (`gen_v3d71_shaders.cpp`, `malum-air2v3d`) use Mesa's MIT-licensed Broadcom V3D 7.1 compiler and CLE definitions.

7. **Ken-u/Mali and Ken-u/MaliMetal (`malum-kext/mali_rk3588.cpp`, `mali_supply_rk3588.cpp`, `mali_uapi.h`; `malum-metal/drm-mali/malum_drm_mali.c`, `mali_selftest.c`)**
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
