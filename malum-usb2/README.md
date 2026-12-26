# USB 2 ports of the RK3588

macOS for virtual Macs has drivers for xHCI only. The two USB 2 ports of an Orange Pi 5 Plus are at EHCI and OHCI controllers.
`malum_usb2d` drives these as a program: macOS has an interface for that (`IOUSBHostControllerInterface`, IOUSBHost.framework),
and Apple's drivers for hubs, disks, keyboards and so on work on top of it.

| File | Content |
|---|---|
| `malum_usb2d.m` | Commands and transfers between macOS and the controllers; each port is a controller of its own for macOS |
| `port.c` | The port: at EHCI for 480 Mbit/s, else switched to its OHCI companion |
| `ehci.c`, `ohci.c` | The controllers, after their specifications (EHCI 1.0, OHCI 1.0a) |
| `hcd.c` | Memory, transfers in pieces of a buffer that the controller reaches, polling |
| `../malum-kext/usb2_rk3588.cpp` | The kernel's part: lends registers and 8 MiB below 4 GiB to one program of root |
| `org.malum.usb2.plist` | Starts it at boot, and again after a crash |

`build.sh` builds it on a Mac, or on the board, with the Command Line Tools. Install the program as `/usr/local/malum/malum_usb2d`
and the plist in `/Library/LaunchDaemons`. The kernel needs the boot-arg `malum_usb2_dma`, for sound and
cameras also `AppleUSBUserHCI-isoch=1`, which is Apple's own and off without it, and U-Boot has to have started the
controllers (`rkusb` or `usb start`). The log is `/var/log/malum_usb2d.log`; with `-v` it has every command and control transfer.

## Tests

- `tests/test_usb2_qemu.py` of the repository runs all but `malum_usb2d.m` on QEMU's EHCI with an OHCI companion, in a Linux guest
  without USB drivers (`MALUM_LINUX_IMAGE`: any arm64 kernel): disks at 480 Mbit/s and at 12 behind a hub, keyboards at both, a
  mouse behind a hub, short packets, stalls, transfers that are taken back, sound at 12 Mbit/s. The test looks at a transfer only
  when the controller has reported something, as with interrupts.
- `tests/test_usb2_timed.py`: isochronous transfers of `ehci.c`, for which QEMU has no device, against a model of the controller.
- `PRETEND=1 ./build.sh` builds it with devices that do not exist instead of the hardware, to test it with Apple's drivers: a hub, a
  disk, a slow keyboard, a headset and a source of data at the rate of a camera. SIGUSR1 pulls the hub out and plugs it in again.
  `tests/headset.c` plays through Apple's sound system and compares what arrived, `tests/source.m` reads the source.
- At its start each controller has to show that it reaches the memory: EHCI by going round its list, OHCI by writing the number of
  the frame.

## Limits

- **Not tried with a real device yet.** Slower devices behind a hub at 480 Mbit/s (split transactions) are untested even in QEMU,
  whose hub has 12 Mbit/s.
- Isochronous IN transfers need the kernel of this repository: Apple's copies nothing back for controllers whose driver is a program
  (`malum_usb2_copy_back`, `usb2_rk3588.cpp`).
- What a microphone hears has only been compared for the source, not through Apple's sound system.
- Isochronous packets do not interrupt: while there are such pipes, the program looks at the controllers each millisecond. All
  other transfers do; at its start each controller has to show that its interrupts arrive, or the program looks at it all the time.
- A pipe has one transfer at a time, of 64 KiB at most.
- `com.apple.developer.usb.host-controller-interface` is the entitlement that Apple wants for the interface. macOS on this port
  takes a program of root without it, and ends one that claims it without Apple's signature.
