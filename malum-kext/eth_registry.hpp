#pragma once
/* en0 in the I/O Registry (IOEthernetInterface), for network drivers that use ifnet_attach(). */

#include <stdint.h>

namespace malum::eth {

using IfnetFn = void *(*)();

/* What System Information shows. It lists the interface only below a PCI device. */
struct Card {
    const char *pci_name; /* as "pci10ec,8125", on Apple's bridge (apple_usb_bridge.hpp) */
    const char *model;
    const char *medium; /* the fastest */
    uint64_t speed;     /* bits per second */
};

/* Publish en0. mac: 6 bytes, or null if unknown. ifnet: returns en0's ifnet, or null while there is none. */
void register_en0(const uint8_t *mac, IfnetFn ifnet, const Card *card = nullptr) noexcept;

} // namespace malum::eth
