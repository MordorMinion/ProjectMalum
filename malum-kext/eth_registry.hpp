#pragma once
/* en0 and en1 in the I/O Registry (IOEthernetInterface), for network drivers that use ifnet_attach(). */

#include <stdint.h>

namespace malum::eth {

using IfnetFn = void *(*)();

/* What System Information shows. It lists the interface only below a PCI device. */
struct Card {
    const char *pci_name; /* as "pci10ec,8125", on Apple's bridge (apple_usb_bridge.hpp) */
    const char *pci_location;
    const char *model;
    const char *medium; /* the fastest */
    uint64_t speed;     /* bits per second */
};

inline constexpr uint32_t kMaxInterfaces = 2u;

/* Publish en0 or en1. mac: 6 bytes, or null if unknown. ifnet: returns its ifnet, or null while there is none. */
void register_interface(uint32_t unit, const uint8_t *mac, IfnetFn ifnet,
                        const Card *card = nullptr) noexcept;

} // namespace malum::eth
