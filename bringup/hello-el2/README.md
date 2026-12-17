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
