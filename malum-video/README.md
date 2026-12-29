# Video decoding on the RK3588

macOS decodes H.264, HEVC and VP9 with 8 and 10 bits with the RK3588's decoder VDPU381, and AV1 with its VDPU981. Safari, QuickTime Player, the screen saver and
everything else that uses AVFoundation or VideoToolbox gets it without knowing.

| File | What it does |
|---|---|
| `../malum-kext/vdec_rk3588.cpp` | The kernel's part: power, clocks, one job at a time, and an address space per program in the decoder's IOMMU, with nothing in it but that program's buffers |
| `../malum-kext/rga_rk3588.cpp` | The kernel's part for 10 bits: one of the chip's 2D engines (RGA3) makes 16 bits for each number out of the decoder's 10 |
| `../malum-kext/av1_rk3588.cpp` | The kernel's part for AV1, a decoder of its own with an IOMMU of another make. The programs' buffers have the same addresses in both |
| `build_mpp.sh`, `mpp-macos.patch`, `shim/` | Rockchip's library MPP for macOS: it reads the streams and makes the decoder's registers |
| `bundle_licenses.py` | The licence texts of what others wrote, for the bundle: `Contents/Resources/Licenses.txt` |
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
pictures that were shown again looked as the first time.

AV1: 26 films from SVT-AV1 and libaom, 8 and 10 bits, 130x98 to 3840x2160, with film grain, tiles, blocks of 128 pixels, screen content,
lossless, super-resolution, and up to nine sizes within one film. All 864 pictures were the same as ffmpeg's, also in 40 runs with four films at once, of which some were
H.264 and HEVC. Safari plays AV1 with 10 bits in MP4 and with 8 in WebM. Without the plug-in macOS plays no AV1 on this board ("Cannot Decode"). For super-resolution, sizes that are odd, and
motion data of reference pictures with super-resolution MPP had to be corrected (`mpp-macos.patch`).

Damaged films (40 and 2000 wrong
bits) end without a crash and leave the decoder working. Pictures per second, the best of three runs of `vttest -q`:

| Film | This decoder | macOS's software |
|---|---|---|
| H.264, 1920x1080, 80 Mbit/s | 144 | 18 |
| H.264, 1920x1080, 8 Mbit/s | 645 | 149 |
| HEVC, 1920x1080, 12 Mbit/s | 292 | 140 |
| HEVC with 10 bits, 1920x1080, 12 Mbit/s | 264 | 117 |
| HEVC with 10 bits, 3840x2160, 25 Mbit/s | 143 | 69 |
| HEVC, 3840x2160, 30 Mbit/s, level 5.1 | 184 | |
| VP9, 1280x720, 3 Mbit/s | 392 | has none |
| AV1, 1920x1080, 6 Mbit/s | 255 | has none |
| AV1 with 10 bits, 1920x1080, 6 Mbit/s | 243 | has none |
| AV1, 3840x2160, 26 Mbit/s | 70 | has none |
| AV1 with 10 bits, 3840x2160, 26 Mbit/s | 63 | has none |

Processor time of the decoder's process per picture, with copying and without:

| Film | Copied | Straight |
|---|---|---|
| H.264, 1920x1080 | 1.56 ms | 0.94 ms |
| HEVC, 3840x2160 | 4.42 ms | 2.20 ms |
| HEVC with 10 bits, 3840x2160 | 5 to 6 ms | 2.3 ms |
| HEVC, H.264 or VP9 with 10 bits, 1920x1080 | 2.6 ms | 1.5 ms |
| AV1 with 8 or 10 bits, 1920x1080 | | 1.2 ms |
| AV1, 3840x2160 with 8 and with 10 bits | | 2.4 and 2.9 ms |

A quarter of what is left goes into the caches: they are cleaned after each picture, since the decoder does not see them, and before it
only if a program wrote to the surface in between, which its seed tells. `vttest -w` paints over each picture to try that.

## Limits

- HEVC with 4:2:2 or 4:4:4 goes to macOS's software. H.264 with 4:2:2 or 4:4:4 does not play, with or without this. The same goes for AV1 with 4:2:2 or 4:4:4, with 12 bits
  or without colour. macOS tells programs that these play, too, as it does for any hardware.
- `kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder` is not answered for a session, `VTIsHardwareDecodeSupported()` is right.
- With 8 bits the decoder writes straight into macOS's pictures, and with AV1 always. With 10 bits the other decoder has a buffer of its own, and the 2D engine
  puts the picture into macOS's. The processor copies films below 128 pixels with 10 bits, films that are cropped at the left or the top, rows whose length CoreVideo does not have (854 pixels), and all after a change of size within a stream.
- The driver uses one of the VDPU381's two cores. AV1 has one.
- macOS takes the levels of HEVC from the plug-in's `Info.plist`: 5.1 to play (3840x2160 with 60 pictures a second), 5.2 to decode. More was not tried, and Safari
  says no to it. macOS concludes from this that Dolby Vision is decoded by hardware too, which nobody has tried.
- Not tried: VP9 that changes its size without a new format description, films above 3840x2160, sleep.
