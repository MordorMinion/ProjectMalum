# M3 without a serial console: the RAM log card

XNU never returns to U-Boot, so the M1 trick (save the report after the program exits) does not work for
the kernel. Instead the console is copied into RAM, and U-Boot saves it after the board resets.

## Pieces

| Piece | What it does |
| --- | --- |
| `console_16550.patch_image_ring` | Rewrites the kernel's 30-instruction console block. The five entry points stay at their offsets; transmit writes THR, then appends the byte to a 1 MiB ring and cleans its cache line to DRAM (`dc cvac`). Init's entry is the mirror, so each init call adds one stray byte (`w0`, usually NUL) |
| `malum_el2.c`, `MALUM_RAMLOG_PA` | The stub appends what it prints to the same ring (MMU off, with `dc civac` around each access) |
| `malum_el2.c`, `MALUM_WDT_BASE` | Traps WFI and feeds the RK3588 watchdog (`WDT_NS`, `0xfeaf0000`) on every trap until `MALUM_WDT_DEADLINE_S` (300 s) |
| `pack_rk3588.py --ramlog` | Builds all of the above. The ring payload goes between boot_args and `RD_PA`: header page at `0x482ff000` (magic, u32 write index in its last word) and text at `0x48300000`. It lies inside `topOfKernelData`, so XNU maps it (VA = PA − `PHYS_BASE` + `VIRT_BASE`) and never allocates it. Stage 1 zeroes it at every boot |
| `m3_card.py` | Builds the card: U-Boot, `boot.scr`, the packed image |

## The card

```bash
python3 boards/rk3588-common/pack_rk3588.py --ramlog --out build/rk3588/malum-rk3588-ramlog.img
python3 bringup/m3-ramlog/m3_card.py --image build/rk3588/malum-rk3588-ramlog.img \
    --u-boot <path>/u-boot-rockchip.bin        # build/rk3588/m3-sdcard-rk3588.img, 272 MiB
```

U-Boot as for the M1 card (`bringup/hello-el2/README.md`), plus `CONFIG_CMD_SETEXPR=y` and
`CONFIG_DISPLAY_CPUINFO=y` (for the `reset_reason` variable). `boot.scr` has three passes:

1. **No m3 files:** fill a 64 KiB canary at `0x482c0000` with `0x5a5aa5a5`, load the image, arm the
   watchdog (TOP 15: 2³¹ cycles of 24 MHz, about 89 s), save the environment as `m3-started.txt` (with
   two watchdog counter readings), then `booti`.
2. **After the reset:** save the header and ring as `m3-ramlog.bin`, and save `m3-result.txt`: the
   canary check (`m3_canary=intact|changed`), `reset_reason` (expect `WDOG`), the raw `CRU_GLB_RST_ST`
   and the ring index.
3. **`m3-ramlog.bin` present:** nothing. Delete the m3 files to run again.

The board resets about 89 s after the kernel stops trapping to the stub (a hang with interrupts
masked, or an EL2 fault), and at most about 300 + 89 s after the stub starts. Turning the power off and
on also runs pass 2, but a cold start most likely loses RAM.

`m3_card.decode_ramlog()` turns `m3-ramlog.bin` back into text.

## Open question

Whether DRAM keeps its contents through the watchdog reset on this board. TF-A routes the watchdog to a
first global reset and to the PMIC reset output, and the DDR init blob runs again. `m3_canary` answers
it on the first run.

## Verified

On QEMU (`tests/test_rk3588_m3_card.py`, with `MALUM_SLOW_TESTS=1`): QEMU's own U-Boot runs the qemu profile
card (PL011, no watchdog), Malum runs for 60 s, and the QEMU monitor resets the machine. The second pass
then saves a ring equal to the console output from the stub banner to the reset, and the canary is intact.
`rk3588_profile_qemu.py --ramlog` checks the ring against the console up to the single-user shell.
Not yet run on the board.
