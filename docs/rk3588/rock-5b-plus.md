# Radxa ROCK 5B+

**Nobody has started anything on this board yet.** It has the same chip as the [Orange Pi 5 Plus](HOWTO.md), so most drivers should fit as they are. This page
says what is prepared, what is different, and in which order to try it. The board here has **8 GB**.

![The top of the ROCK 5B+: nothing is tested; what has a driver, and what has none](images/rock-5b-plus-front.webp)
![The bottom of the ROCK 5B+: two M.2 slots for SSDs, the SD card slot, the network chip](images/rock-5b-plus-back.webp)

<sub>Photos of the board: "Radxa-docs" by Radxa Computer (Shenzhen) Co., Ltd., [docs.radxa.com](https://docs.radxa.com/en/rock5/rock5b/getting-started/introduction),
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/); changed: Radxa's labels taken out and this project's put in. The labelled pictures are under the same licence.</sub>

## What is different from the Orange Pi 5 Plus

From the board's device tree in U-Boot v2026.10, Radxa's product brief (revision 1.2) and U-Boot's memory map.

| | Orange Pi 5 Plus | ROCK 5B+ | What it means |
|---|---|---|---|
| Memory | 16 GB LPDDR4X | 8 GB LPDDR5 | macOS can only have one piece of it: **3.9 GB** above 4 GiB. The 3.1 GB below are for the GPU, which can borrow 1 GB more |
| SSD | one slot, four lanes | two slots, two lanes each, at two controllers | `NVME_BAR` in the start script: the address of the slot that is used |
| USB 3 ports | one controller and a hub | a controller each | The second one takes the place of the USB-C port's |
| Network | two ports | one | The same chip at the same controller as the Orange Pi's first port |
| Headphones, microphone | ES8388 | ES8316 | No driver |
| Fan | PWM 3 | PWM 1 | An argument |
| Serial console | three pins of their own | pins 6, 8, 10 of the 40-pin header | See below |
| Wi-Fi and Bluetooth | a slot | on the board | No driver for either |

## What is prepared

- `boards/rk3588-common/rock_5b_plus.sh` makes the kernel image, with `RAM_GB` and `NVME_BAR`
- `boards/rk3588-common/u-boot/build.sh SOURCE OUT rock-5b-plus` makes the second U-Boot. It leaves voltages and clocks as U-Boot sets them, but for the
  Cortex-A76 at 1608 MHz. The Orange Pi's higher ones come later, after a look at this board's supplies
- `bringup/hello-el2/sdcard.py` makes a card for the very first start, which reports memory, cores and firmware, and writes nothing but the card

Checked without the board: both U-Boots build, the kernel image packs for 8 GB, and the tests know the layout.

## At the board

**Needed:** a heat sink and a fan, a power supply of 24 W or more (40 W with an SSD, says Radxa), an SD card, a serial adapter for **3.3 V** that can do
1,500,000 baud, a network cable, an SSD that may be erased.

Serial adapter to the 40-pin header (pin 1 is the one next to the fan plug, in the inner row; the even numbers are at the edge of the board):

| Pin | Board | Adapter |
|---|---|---|
| 6 | ground | GND |
| 8 | sends (UART2 TX) | RX |
| 10 | receives (UART2 RX) | TX |

**Never connect the adapter's 5 V or 3.3 V wire.** Pins 2 and 4 beside them are the board's 5 V.

In this order, each only when the one before went well:

- [ ] **1. The report card.** Card in, serial adapter on, power on, no SSD yet. After about a minute the card has `m1.log`, and the same is on the console. To compare
      with the plan: the memory banks (one has to be 0x100000000 to 0x200000000), eight cores, `verdict=PASS`
- [ ] 2. With the SSD in: at U-Boot's prompt `pci enum; nvme scan; pci bar 01.00.00` and so on, for the addresses of the drive and the network chip
- [ ] 3. The second U-Boot from the card: a picture on HDMI 1, the fan, `rkcpu` with the temperatures and voltages
- [ ] 4. The kernel over the network with the watchdog on, first up to the serial log, then with the SSD
- [ ] 5. The desktop, and then one item after the other of the pictures above

What stays off until somebody has looked: higher voltages, the USB-C port (its 5 V and what negotiates the power supply), and the SPI flash, which nothing here writes to.

## Two boards at one NanoKVM

Planned: both boards at an HDMI and USB switch (TESmart HKS401-E23), and that at the NanoKVM. Its maker names switching by hotkey, mouse, remote control and button, and EDID
emulation, so a board should keep its picture while the other one is shown. To be tried: whether the hotkey gets through the NanoKVM's keyboard, whether macOS keeps
keyboard and mouse when it is switched away, and what name of a monitor it sees.

- Picture, keyboard and mouse are at one board at a time. Tests over the network and the serial console run on both at once.
- Each board needs its **own serial adapter**, and its own smart plug to be switched from afar.
