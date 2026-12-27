# To do

Open issues and plans of the RK3588 port, the ones that matter most first in each part. Take a line out when it is done, and put
what was measured into [bringup-log.md](bringup-log.md). What needs somebody at the board is in [hands-on.md](hands-on.md).

## Next

- [ ] **Games are slower than in Linux** (46 to 99 %, [performance.md](performance.md)). vkQuake is the game to measure Metal with: it is the
      same source on both systems and works the GPU. To find out, in this order:
  - [ ] The OpenGL games: Doom 3 95 of 138, OpenArena 142 of 173, Luanti 142 of 202. The thread that translates OpenGL to Metal sets
        the pace in Doom 3: 91 % busy, half of it Apple's own code. This port's driver is 26 %, spread thinly: recording a draw 9,
        `-commit` 6, buffers over the program's memory 3 (an import into the GPU for each)
  - [ ] vkQuake without ambient occlusion: 273 of 391
  - [ ] WindowServer draws the whole desktop in 16-bit floats, 8 bytes a pixel, which the kernel turns into 8 bits a colour for the
        display. Two things make it: our driver reports the colorimetry "Default RGB" as AppleParavirtDisplay does (10 would be
        sRGB), and `CADeviceIsVirtualized()` is true (`IOMFBDisplay::framebuffer_pixel_format()` in QuartzCore 26B131). With both
        changed, the second by a debugger, the desktop looks the same, Doom 3 has 93.9 instead of 91.2, vkQuake 123.2 and 121.8,
        OpenArena 138.6 and 135.9, two runs each in turns, and the copy takes 1.2 ms less. A dozen other decisions hang on the second
  - [ ] Multisampling together with effects that break up the pass: all samples go to memory and back
  - [ ] How many GPU cycles a picture takes in macOS, for the game and for WindowServer's drawing
  - [ ] What WindowServer and `malum_gpud` read and write for each picture: beside a game they slow memory by 20 % more than Weston
  - [ ] SuperTuxKart with OpenGL: half of the main thread is `dynamic_cast` of Apple's C++ library. Of the game's own making, so last.
- [ ] **No SD card:** all that is needed lies on the SSD, and a UEFI in the SPI flash can start it ([HOWTO](HOWTO.md#without-a-card)). To do: the
      first start with the card pulled out ([hands-on.md](hands-on.md)), and then this project's own U-Boot in the SPI flash, which
      saves the UEFI's 10 s and is the way for boards that have nothing there.
- [ ] **Explore showing macOS's picture directly,** without the kernel's copy of it for the display (2 to 4 ms of a core for each picture).
      For later, or for the main project, whose displays have the same copy. What is known: the RK3588's display controller cannot read
      the 16-bit floats that WindowServer draws in, so either WindowServer has to draw in 8 bits (above) and the controller reads its
      surfaces through its IOMMU, or a pass of the GPU converts the picture; and the pointer needs a layer of its own in the
      controller. Doing the copy twice costs Doom 3 4 % and vkQuake 1 %, so games gain little; the desktop saves the core's time
- [ ] **Radxa Rock 5B+**: addresses, supplies, HDMI port. Another port of this project, [0x6e3078's](https://github.com/0x6e3078/ProjectMalum/tree/%2Bfeat/rk3588-bringup),
      runs on the Rock 5B: its addresses, reset lines and USB ports are the place to start

- [ ] **A check of what the desktop looks like** after each change of the GPU driver: login window, Dock and widgets against a picture that
      was right. The clock and the widgets' text were missing for three commits while all tests passed.

## Known faults

- [ ] **At the login window `audiomxd` and `configd` keep more than one core busy** until somebody logs in. macOS's sound service asks the
      one for Bluetooth headphones, which wants to know who is logged in, takes "nobody" for a crash of that service and asks again, 950
      times a second. There is no setting for it (`BTAudioRoutingRequest isSupported` is a constant).
- [ ] The first minute and a half after logging in is slow while macOS starts its services: Doom 3 has 49 pictures a second in the first
      half minute, 57 in the second, and its full 94 after that.
- [ ] `fairplayd` and `nsattributedstringagent` crashed once each in 90 minutes with several restarts. Nothing visible came of it, and
      the reason is not known.
- [ ] Two programs that both need more than the GPU's largest tiler heap can lose jobs after 5 s ([drm-mali](../../malum-metal/drm-mali/README.md)).
- [ ] The driver knows AppKit's finished OpenGL picture by an offset in macOS 26B131. In another version OpenGL programs wait for each
      picture again ([programs](../../malum-metal/programs/README.md)).
- [ ] `test_install_cli` and `test_nvme_irq`, both from the original project, fail on a busy computer and pass on a quiet one.

## Not there yet

- [ ] The other way round, memory below 4 GiB that the GPU does not need for macOS: the kernel takes one piece of memory only
- [ ] What the GPU has borrowed does not count for the program that uses it, in Activity Monitor for example
- [ ] Metal: arrays of more than 32 textures in an argument buffer, as engines with "bindless" textures have them
- [ ] The second HDMI output, the HDMI input, DisplayPort over USB-C
- [ ] The SD card in macOS: 0x6e3078's port (above) has a driver, `rk3588_dwmmc.cpp`, that its macOS starts from
- [ ] eMMC, Wi-Fi in the M.2 slot for it, the 40-pin header, speaker, infrared, power button, LED
- [ ] The NPU, and the chip's decoder for AV1
- [ ] Video: decode straight into macOS's pictures, wait for the decoder's interrupt, use its second core ([limits](../../malum-video/README.md#limits))
- [ ] More than 340 MHz of pixel clock: 4K at 60 Hz
- [ ] The eighth processor core, which only starts the others. 0x6e3078's port (above) stays on that core and has all eight
- [ ] `install.sh` leaves out [malum_usb2d](../../malum-usb2/README.md), which the USB 2 ports need

## Not tested

- [ ] The first start of a new drive on the board, after [HOWTO.md](HOWTO.md): so far in QEMU only
- [ ] NVMe: writes from odd addresses, and a drive that fails
- [ ] Rosetta 2, an Apple Account, Apple's updates
- [ ] Running for longer than a few hours
