# RK3588 common board support

Code shared by the RK3588 boards (Orange Pi 5 Plus first, Rock 5B+ at M11). Profile for M2 to M4: macOS
runs as one CPU on the boot Cortex-A55 (`docs/rk3588/cpu-affinity-and-gic.md`).

| File | Role |
| --- | --- |
| `pack_rk3588.py` | Builds the boot image: stage 1 plus its payloads, one Linux arm64 Image for U-Boot `booti` |
| `stage1/` | Position-independent stage 1: copies the payloads to their physical addresses, enters the EL2 stub |
| `rk3588_boot_data.py` | Apple device tree and `boot_args` for the RK3588 (GIC-600, UART2, 24 MHz, memory layout) |
| `console_16550.py` | Rewrites the kernel's PL011 console functions for the RK3588's 16550 UART |

The EL2 stub is upstream's `malum-xlate/malum_el2.c`, built with `-DMALUM_UART_16550` for UART2.

## Build

Needs the M0 inputs (`malum-xlate/README.md`, "Booting in QEMU") and `aarch64-linux-gnu-gcc`.

```bash
python3 boards/rk3588-common/pack_rk3588.py                   # M3: kernel console, no ramdisk (78 MiB)
python3 boards/rk3588-common/pack_rk3588.py --with-ramdisk    # M4: adds the 358 MiB APFS ramdisk
python3 boards/rk3588-common/pack_rk3588.py --reserved 0x40000:0x100000 ...   # firmware regions from M1
```

The image goes to `build/rk3588/malum-rk3588.img`. It contains Apple's kernel and stays out of the repository.
Its sha256 differs on every build (the device tree carries a fresh random seed): log the hash of the image
you boot.

`bringup/qemu-gicv3/rk3588_profile_qemu.py` boots the same packing on QEMU virt (PL011 instead of the
16550, QEMU's timer and MMIO addresses) to the single-user shell; `tests/test_rk3588_pack.py` checks stage 1
with synthetic payloads.

## Boot on the Orange Pi 5 Plus

Run M1 (`bringup/hello-el2`) first: its memory report goes into `--reserved`.

1. Copy the image to a partition U-Boot can read (from the SSD it takes 0.2 s, from an SD card 7) and open the serial console at 1,500,000 baud with logging.
2. At the U-Boot prompt, check the load address. The image must lie entirely below `0x3ff80000` (or at or
   above the end of kernel memory, `0xeef04000`); stage 1 refuses to run otherwise:

   ```
   printenv kernel_addr_r
   load mmc 1:1 ${kernel_addr_r} malum-rk3588.img
   booti ${kernel_addr_r} - ${fdtcontroladdr}
   ```

3. Expected serial output, in order: `[RK3588-S1] Malum stage 1 at ...`, one `copy` line per payload (the
   kernel copy runs with caches off and may take a few seconds), `[PI5-M27-EL2] ...` from the EL2 stub, then
   the kernel log on the patched console.

M3's exit is the kernel log reaching `bsd_init` (without a ramdisk it then waits for a root device), or a
clean panic with a backtrace. Without an RTC the kernel waits about 60 s and its clock starts at 1970
(Gitea issue #15). None of this has run on the board yet.
