# Video decoding on the RK3588

macOS decodes H.264, HEVC and VP9 with 8 and 10 bits with the RK3588's decoder VDPU381. Safari, QuickTime Player, the screen saver and
everything else that uses AVFoundation or VideoToolbox gets it without knowing.

| File | What it does |
|---|---|
| `../malum-kext/vdec_rk3588.cpp` | The kernel's part: power, clocks, one job at a time, and an address space per program in the decoder's IOMMU, with nothing in it but that program's buffers |
| `../malum-kext/rga_rk3588.cpp` | The kernel's part for 10 bits: one of the chip's 2D engines (RGA3) makes 16 bits for each number out of the decoder's 10 |
| `build_mpp.sh`, `mpp-macos.patch`, `shim/` | Rockchip's library MPP for macOS: it reads the streams and makes the decoder's registers |
| `mpp_malum.c` | MPP's memory and device on top of the kernel's part |
| `plugin.c`, `vt_decoder_spi.h`, `Info.plist` | The plug-in for VideoToolbox: from the container's form to MPP and from MPP's pictures to macOS's |
| `vdectest.c`, `vttest.m` | Tests on the board: MPP alone, and AVFoundation with whatever decoder macOS chooses. Both print a CRC-32 per picture. |

## Build and install

```bash
MACOS_SDK=<MacOSX.sdk> malum-video/build_plugin.sh WORK
malum-video/install.sh root@BOARD WORK
```

Then pack the kernel image with `$(cat WORK/trust.args)` and `malum_vdec=1`, which `boards/rk3588-common/orangepi_5_plus.sh` sets, and
restart. Without the image's trust Safari cannot load the plug-in and goes on decoding in software. To go back to macOS's
decoders, delete `/System/Library/Video/Plug-Ins/MalumVideoDecoder.bundle`.

The plug-in is on the System volume, as the Metal driver is. From `/Library/Video/Plug-Ins` macOS takes only plug-ins that Apple has
signed.

## What was tested

On the Orange Pi 5 Plus, each picture against ffmpeg's: H.264 with B pictures, interlaced, 640x360 to 1920x1080, sizes that are cropped;
HEVC with 8 and 10 bits up to 3840x2160; VP9; H.264 (High 10) and VP9 (profile 2) with 10 bits. All were the same bit for bit, also with four films at once (72 runs). Films cropped at the left and the top are right, too. In Safari 178
pictures that were shown again looked as the first time. Damaged films (40 and 2000 wrong
bits) end without a crash and leave the decoder working. Pictures per second, the best of three runs of `vttest -q`:

| Film | This decoder | macOS's software |
|---|---|---|
| H.264, 1920x1080, 80 Mbit/s | 144 | 18 |
| H.264, 1920x1080, 8 Mbit/s | 645 | 149 |
| HEVC, 1920x1080, 12 Mbit/s | 292 | 140 |
| HEVC with 10 bits, 1920x1080, 12 Mbit/s | 264 | 117 |
| HEVC with 10 bits, 3840x2160, 25 Mbit/s | 143 | 69 |
| VP9, 1280x720, 3 Mbit/s | 392 | has none |

Processor time of the decoder's process per picture, with copying and without:

| Film | Copied | Straight |
|---|---|---|
| H.264, 1920x1080 | 1.56 ms | 0.94 ms |
| HEVC, 3840x2160 | 4.42 ms | 2.20 ms |
| HEVC with 10 bits, 3840x2160 | 5 to 6 ms | 2.3 ms |
| HEVC, H.264 or VP9 with 10 bits, 1920x1080 | 2.6 ms | 1.5 ms |

A quarter of what is left goes into the caches: they are cleaned after each picture, since the decoder does not see them, and before it
only if a program wrote to the surface in between, which its seed tells. `vttest -w` paints over each picture to try that.

## Limits

- HEVC with 4:2:2 or 4:4:4 goes to macOS's software. H.264 with 4:2:2 or 4:4:4 does not play, with or without this. AV1 is another decoder on the chip, which has no driver.
- `kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder` is not answered for a session, `VTIsHardwareDecodeSupported()` is right.
- With 8 bits the decoder writes straight into macOS's pictures. With 10 bits the decoder has a buffer of its own, and the 2D engine
  puts the picture into macOS's. The processor copies films below 128 pixels with 10 bits, films that are cropped at the left or the top, rows whose length CoreVideo does not have (854 pixels), and all after a change of size within a stream.
- The driver uses one of the chip's two cores.
- Not tried: streams that change their size without a new format description, films above 3840x2160, sleep.
