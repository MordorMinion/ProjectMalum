# To do

Open issues and plans of the RK3588 port, the ones that matter most first in each part. Take a line out when it is done, and put
what was measured into [bringup-log.md](bringup-log.md). What needs somebody at the board is in [hands-on.md](hands-on.md).

## Next

- [ ] **Games are slower than in Linux** (46 to 99 %, [performance.md](performance.md)). vkQuake is the game to measure Metal with: it is the
      same source on both systems and works the GPU. To find out, in this order:
  - [ ] The OpenGL games: Doom 3 94 of 138, OpenArena 137 of 173, Luanti 122 of 202. The thread that translates OpenGL to Metal sets
        the pace; 28 % of it are this port's driver, and 7 % a question of AppKit's to WindowServer for each picture
        (`SLSGetSurfaceOpacity`)
  - [ ] vkQuake without ambient occlusion: 273 of 391
  - [ ] Luanti had 131 before WindowServer read the pictures where they are, and has 122 since
  - [ ] The kernel copies each picture of the screen for the display, 3 to 4 ms of a core. The display could read WindowServer's
        surface itself, through its IOMMU
  - [ ] Multisampling together with effects that break up the pass: all samples go to memory and back
  - [ ] How many GPU cycles a picture takes in macOS, for the game and for WindowServer's drawing
  - [ ] What WindowServer and `malum_gpud` read and write for each picture: beside a game they slow memory by 20 % more than Weston
  - [ ] SuperTuxKart with OpenGL: half of the main thread is `dynamic_cast` of Apple's C++ library. Of the game's own making, so last.
- [ ] **Memory shared between processor and GPU as they need it.** The split is fixed when the kernel image is made: 11.9 GB and up to
      2 GB. About 1.5 GB below 4 GiB are not used at all, because the kernel takes one piece of memory only.
- [ ] **No SD card:** the whole system on the M.2 drive. The RK3588 cannot start from NVMe, so U-Boot has to go into the SPI flash.
- [ ] **Radxa Rock 5B+**: addresses, supplies, HDMI port

- [ ] **A check of what the desktop looks like** after each change of the GPU driver: login window, Dock and widgets against a picture that
      was right. The clock and the widgets' text were missing for three commits while all tests passed.

## Known faults

- [ ] **The video screen saver** starts after 20 minutes and keeps two to three cores busy, since there is no video decoder in
      hardware. Off on this project's board; a new installation still has it.
- [ ] **The clock** has no driver for the board's clock chip. macOS starts with the time at which the kernel image was made, until it
      reaches a time server.
- [ ] **The first five minutes after a start are slow** while macOS indexes files and more: Doom 3 has 53 to 62 pictures a second then, and
      80 later.
- [ ] `fairplayd` and `nsattributedstringagent` crashed once each in 90 minutes with several restarts. Nothing visible came of it, and
      the reason is not known.
- [ ] Two programs that both need more than the GPU's largest tiler heap can lose jobs after 5 s ([drm-mali](../../malum-metal/drm-mali/README.md)).
- [ ] The driver knows AppKit's finished OpenGL picture by an offset in macOS 26B131. In another version OpenGL programs wait for each
      picture again ([programs](../../malum-metal/programs/README.md)).
- [ ] `test_install_cli` and `test_nvme_irq`, both from the original project, fail on a busy computer and pass on a quiet one.

## Not there yet

- [ ] Metal: arrays of more than 32 textures in an argument buffer, as engines with "bindless" textures have them
- [ ] The second HDMI output, the HDMI input, DisplayPort over USB-C
- [ ] The SD card and eMMC in macOS, Wi-Fi in the M.2 slot for it, the 40-pin header, speaker, infrared, power button, LED
- [ ] Video decoding in hardware, and the NPU
- [ ] More than 340 MHz of pixel clock: 4K at 60 Hz
- [ ] The eighth processor core, which only starts the others
- [ ] `install.sh` leaves out [malum_usb2d](../../malum-usb2/README.md), which the USB 2 ports need

## Not tested

- [ ] The first start of a new drive on the board, after [HOWTO.md](HOWTO.md): so far in QEMU only
- [ ] NVMe: writes from odd addresses, and a drive that fails
- [ ] Rosetta 2, an Apple Account, Apple's updates
- [ ] Running for longer than a few hours
