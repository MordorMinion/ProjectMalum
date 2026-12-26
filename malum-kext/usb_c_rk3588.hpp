// SPDX-License-Identifier: MIT
#pragma once

/* The USB-C port of the Orange Pi 5 Plus as a USB 3 host: FUSB302 at I2C 6, its 5 V, and the lanes of USBDP PHY 0. The
 * controller behind it, USB3OTG_0, is Apple's driver's (boot-arg malum_xhci_bar2=0xfc000000). */
namespace malum::usb_c {

/* With the boot-arg malum_usbc=1. 2: also tries both ways round and the 5 V, if nothing is plugged in. Before Apple's driver
 * starts the controller. */
void start() noexcept;

} // namespace malum::usb_c
