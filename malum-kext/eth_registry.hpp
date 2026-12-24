#pragma once
/* en0 in the I/O Registry (IOEthernetInterface), for network drivers that use ifnet_attach(). */

#include <stdint.h>

namespace malum::eth {

using IfnetFn = void *(*)();

/* Publish en0. mac: 6 bytes, or null if unknown. ifnet: returns en0's ifnet, or null while there is none. */
void register_en0(const uint8_t *mac, IfnetFn ifnet) noexcept;

} // namespace malum::eth
