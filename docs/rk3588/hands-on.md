# Tests that need someone at the board

What could only be checked from afar so far, with what to do and what should happen. Take a line out when it is done, and put
the result into [bringup-log.md](bringup-log.md).

**Monitor** (so far a NanoKVM that takes 1920x1080 only)

- [ ] Pull the HDMI cable of the monitor while macOS runs and plug it in again: the same picture, all windows in their places.
- [ ] Plug in a different monitor while macOS runs: a picture if it takes the present mode; its name in System Settings, Displays.
- [ ] System Settings, Displays: other resolutions (Show all resolutions), and back.
- [ ] Restart with that monitor: its preferred resolution (up to 340 MHz, about 3440x1440 at 60 Hz; a 4K monitor gets less).
- [ ] **Night Shift**, on a monitor and not a television: System Settings, Displays, Night Shift, the slider to "More Warm", "Turn on until tomorrow". If nothing
      gets warmer: `sudo launchctl kickstart -k system/com.apple.corebrightnessd`, and once more.
- [ ] Sound over HDMI, on a monitor or television with speakers.

**USB**

- [ ] Each USB 3 port (blue): keyboard, mouse, a stick (copy a large file there and back), sound.
- [ ] Each USB 2 port (black or white, a driver of its own, see [malum-usb2](../../malum-usb2/README.md)): first a stick directly in
      the port, then a keyboard and a mouse directly, then a hub with those at it. `/var/log/malum_usb2d.log` says what it saw,
      as "port 1: reset, 480 Mbit/s". Then a USB headset or sound card
      (play and record; macOS asks for the microphone) and a webcam (Photo Booth), directly and at the hub.
- [ ] The USB-C port (kernel log: `sudo dmesg | grep USBC`): a USB 3 stick or an adapter with one, then **the same turned over**.
      The log says "a device, plug turned" or "not turned" and "5 V on", and "pulled out: 5 V off" afterwards. In System
      Information it should be at 5 Gbit/s both ways round; at 480 Mbit/s only one way means that the lanes are the wrong way.
      Then a keyboard through an adapter, a hub, and a device that is in the port when the board starts.

**Network**

- [ ] A cable in the second network port (`en1`): an address by itself, and the log line "en1: link up". With both cables in, too.
- [ ] A cable to a switch or computer with 2.5 Gbit/s: "link up, 2500 Mbit/s", and the speed.

**Other**

- [ ] Shut Down from the Apple menu with all eight cores running (since 27 December): the board switches off, as it did with seven.
- [ ] A battery at the clock's connector (two pins, "RTC", 3 V; mind plus and minus). Start once with the network, so that the clock is
      set, then switch off at the plug for some minutes and start without the network cable: the time is right.
- [ ] Headphone jack: plug headphones in while sound plays, **not in the ears yet**, volume low. The kernel log says "headphones
      plugged in". Both sides, no hiss or crackling, silent after pulling them out.
- [ ] The microphone on the board: QuickTime Player, New Audio Recording, "Allow" at macOS's question, speak from half a metre,
      play it back. A headset's microphone needs a kernel with `malum_mic=2`.
- [ ] Start with the SSD's kernel image gone (rename `malum-gpu.img` in its FAT partition): the SD card's takes over.

**SD card** (macOS shows the card that was in the slot at the start, read-only)

- [ ] Writing, with a spare card and a kernel with `malum_sd_rw=1`: copy a large file there and back, eject, read it in another computer.
      Not with the card that starts the board.
- [ ] Pull the card out while macOS runs: nothing but the card's volume should suffer.

**Without the SD card**

- [ ] Switch off, **pull the SD card out**, switch on. The UEFI in this board's SPI flash should wait about 10 s, perhaps with a picture
      of its own on the monitor, and then start macOS from the SSD. If nothing has come after two minutes: switch off, card in again,
      switch on, and all is as before. Nothing is written for it. The serial console says how far it came.

**The ROCK 5B+** (what then has to be done: [todo.md](todo.md#radxa-rock-5b))

- [ ] Connect it: power, a network cable, a monitor at the first HDMI output, and the serial adapter at the 40-pin header (pin 6 ground,
      8 the board's TX, 10 its RX; 1,500,000 baud, **3.3 V**).
- [ ] An SD card of its own with U-Boot, and an SSD that may be erased. A smart plug, so that it can be switched from afar.
- [ ] Note how much memory it has, whether there is a heat sink with a fan, and what is in its SPI flash (does it start anything without
      a card?).
