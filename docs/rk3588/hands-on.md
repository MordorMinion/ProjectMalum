# Tests that need someone at the board

What could only be checked from afar so far, with what to do and what should happen. Take a line out when it is done, and put
the result into [bringup-log.md](bringup-log.md).

**Monitor** (so far a NanoKVM that takes 1920x1080 only)

- [ ] Pull the HDMI cable of the monitor while macOS runs and plug it in again: the same picture, all windows in their places.
- [ ] Plug in a different monitor while macOS runs: a picture if it takes the present mode; its name in System Settings, Displays.
- [ ] System Settings, Displays: other resolutions (Show all resolutions), and back.
- [ ] Restart with that monitor: its preferred resolution (up to 340 MHz, about 3440x1440 at 60 Hz; a 4K monitor gets less).
- [ ] Sound over HDMI, on a monitor or television with speakers.

**USB**

- [ ] Each USB 3 port (blue): keyboard, mouse, a stick (copy a large file there and back), sound.
- [ ] Each USB 2 port (black or white, a driver of its own, see [malum-usb2](../../malum-usb2/README.md)): first a stick directly in
      the port, then a keyboard and a mouse directly, then a hub with those at it. `/var/log/malum_usb2d.log` says what it saw,
      as "port 1: reset, 480 Mbit/s". Then a USB headset or sound card
      (play and record; macOS asks for the microphone) and a webcam (Photo Booth), directly and at the hub.
- [ ] The USB-C port.

**Network**

- [ ] A cable in the second network port (`en1`): an address by itself, and the log line "en1: link up". With both cables in, too.
- [ ] A cable to a switch or computer with 2.5 Gbit/s: "link up, 2500 Mbit/s", and the speed.

**Other**

- [ ] Headphone jack: plug headphones in while sound plays, **not in the ears yet**, volume low. The kernel log says "headphones
      plugged in". Both sides, no hiss or crackling, silent after pulling them out. A microphone does not work there yet.
- [ ] Start with the SSD's kernel image gone (rename `malum-gpu.img` in its FAT partition): the SD card's takes over.
