# hello-el2 (RK3588 milestone M1)

A bare-metal image that U-Boot starts with `booti`, the same way it starts Linux. It answers what M2 and
later milestones assume about the board before any XNU code runs:

- the exception level the firmware hands over (expected: EL2) on every core;
- the ID registers of all eight cores, and per core the M1 checks: EL2, 16 KiB translation granule, no
  pointer authentication, LSE atomics, `CNTFRQ_EL0` = 24 MHz;
- PSCI version and `CPU_ON` on each secondary core (the boot core is a Cortex-A55, MPIDR `0x000`);
- the memory map in the device tree U-Boot passes: the DRAM banks (`/memory` `reg`), the header's
  memreserve entries and every `/reserved-memory` region with its `no-map` flag. M2's memory map needs
  all three, because TF-A and any OP-TEE keep memory the kernel must not touch.

It runs with the MMU and caches off, prints on UART2 (`0xfeb50000`, DW 16550) at the rate U-Boot set
(1,500,000 baud), starts one core at a time so the output never interleaves, and turns each secondary
core off again with PSCI `CPU_OFF`.

## Build

```bash
python3 bringup/hello-el2/build.py    # build/bringup/hello-el2/hello-el2-{rk3588,qemu}.img
```

Needs `aarch64-linux-gnu-gcc` and binutils. The build fails if the image would carry a relocation, because
`booti` may move it to any 2 MiB-aligned address. `tests/test_rk3588_hello_el2.py` boots the `qemu` profile
on QEMU virt (EL2, GICv3) at the `-kernel` address and at a moved address.

## Run on the Orange Pi 5 Plus (mainline U-Boot)

1. Connect a 3.3 V USB-serial adapter to the debug UART header (GND, TX, RX) and open it at
   1,500,000 baud, 8N1, logging to a file:

   ```bash
   picocom -b 1500000 --logfile m1-$(date +%F).log /dev/ttyUSB0
   ```

2. Copy `hello-el2-rk3588.img` to a FAT or ext4 partition U-Boot can read: the SD card, the eMMC, or a USB stick.
3. Power the board and stop autoboot with a key press in the U-Boot countdown. Find the device and partition,
   then load and start the image with U-Boot's own addresses and device tree:

   ```
   mmc list                               # which mmc number is the SD card / eMMC
   ls mmc 1:1 /                           # adjust device:partition until the image is listed
   load mmc 1:1 ${kernel_addr_r} hello-el2-rk3588.img
   booti ${kernel_addr_r} - ${fdtcontroladdr}
   ```

   From a USB stick: `usb start`, then `load usb 0:1 ...`. U-Boot updates `/memory` in the device tree it
   passes to `booti`, which is where the bank list comes from.
4. The run ends with `M1 SUMMARY ... cores=8 pass=8 fail=0` and `M1 DONE`. Send `r` to reset the board
   through PSCI, or cut the power.

Keep the log: it is the M1 evidence, and its line goes in `docs/rk3588/bringup-log.md`.

## Run without a serial console: the M1 SD card

`sdcard.py` builds a card image that runs hello-el2 once and saves the report on the card:

```bash
python3 bringup/hello-el2/sdcard.py --u-boot <path>/u-boot-rockchip.bin
# build/bringup/hello-el2/m1-sdcard-rk3588.img (80 MiB)
```

The card holds U-Boot at sector 64 and a FAT32 partition from 16 MiB with `boot.scr`, `hello-el2.uimg`
and `README.txt`. U-Boot runs `boot.scr`, which:

1. saves U-Boot's environment as `m1-env.txt`;
2. runs `bootm start`, `loados` and `prep` on `hello-el2.uimg`, which applies the same device tree
   fixups as `booti` but returns to the prompt, then saves the fixed-up tree as `m1.dtb`;
3. starts hello-el2 with `go`, with U-Boot's caches on. The boot core cleans the image to memory around
   each secondary core start, since secondaries start with caches off;
4. saves the report as `m1.log`. hello-el2 copies every line it prints into a buffer at image offset
   `0x10000`, and returns the length as `m1len=<hex>` text for `env import`.

`m1-env.txt` doubles as a "started" marker: while it exists, the script does nothing, so a crash that
resets the board cannot loop. `m1-env.txt` without `m1.log` means hello-el2 hung or crashed, and the
serial console is needed to see where. To run it again, delete the three `m1` files.
The script avoids `setexpr` and `dcache`, which the board's default mainline configuration lacks.

Write the image to a microSD card (it replaces everything on the card), insert it, and power on.
On RK3588 the boot ROM tries SPI flash, then eMMC, then the SD card. If SPI flash or the eMMC holds a
bootloader, that U-Boot starts instead: if it is a recent mainline U-Boot, it still finds and runs
`boot.scr` on the card. After about a minute, power off and read the card on a PC.

`tests/test_rk3588_m1_sdcard.py` boots the `qemu` profile card under QEMU's U-Boot (package
`u-boot-qemu`) and checks that the saved `m1.log` equals the serial output.

### U-Boot for the card

Built outside this repository. The DDR init blob is Rockchip's (no open-source replacement for the
RK3588), and BL31 is upstream TF-A:

```bash
git clone --depth 1 -b v2.16.0 https://review.trustedfirmware.org/TF-A/trusted-firmware-a tfa
(cd tfa && git submodule update --init --depth 1 &&
 make CROSS_COMPILE=aarch64-linux-gnu- PLAT=rk3588 bl31)
git clone --depth 1 --filter=blob:none --sparse https://github.com/rockchip-linux/rkbin.git
(cd rkbin && git sparse-checkout set bin/rk35)
git clone --depth 1 -b v2026.10 https://source.denx.de/u-boot/u-boot.git
cd u-boot && make orangepi-5-plus-rk3588_defconfig &&
make CROSS_COMPILE=aarch64-linux-gnu- BL31=../tfa/build/rk3588/release/bl31/bl31.elf \
     ROCKCHIP_TPL=../rkbin/bin/rk35/rk3588_ddr_lp4_2112MHz_lp5_2400MHz_v1.24.bin   # u-boot-rockchip.bin
```

Needs `swig`, `python3-pyelftools`, `libssl-dev` and `libgnutls28-dev` on the build host.

## Reading the result

| Line | Expected on the RK3588 | If not |
| --- | --- | --- |
| `cpu0 ... Cortex-A55 ... CurrentEL=2` | Boot core A55, MPIDR `0x...000`, at EL2 | EL1 means U-Boot or TF-A drops to EL1: M2's EL2 stub needs another entry path |
| `cpu_on ... rc=0` for 7 cores | Every core starts through TF-A's PSCI | A negative `rc` is a PSCI error code (`-2` invalid parameters, `-4` already on) |
| `cpu4`..`cpu7 ... Cortex-A76` | Slots 4 to 7 are the A76 cores (MPIDR `0x400`..`0x700`) | |
| `decoded: ... tgran16=yes pac=none lse=yes` | On all eight cores | `pac=present` would contradict the A55/A76 specification: report it |
| `cntfrq_hz=24000000` | 24 MHz | XNU's timebase in the device tree must use the real value |
| `memory bank N` | Several banks with holes for 32 GB | This is the input for M2's kernel physical base and memory node |
| `memreserve` / `reserved` | Firmware regions, for example TF-A's BL31 near the start of DRAM | Every `no-map` region must stay out of XNU's memory map |

`FAIL` lines name the check that did not hold. A core that never reports prints `FAIL no report within timeout`.
