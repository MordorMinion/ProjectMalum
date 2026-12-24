#pragma once
/* Apple's own USB stack (AppleUSBXHCIPCI and up) on the two RP1 xHCI controllers.
 * Design and kernelcache facts: docs/APPLE-USB-STACK.md. */

namespace malum::apple_usb {

/* Boot-arg malum_usb=apple. Apple's driver then owns both controllers, so xhci_rp1 must not touch them. */
bool selected() noexcept;

} // namespace malum::apple_usb
