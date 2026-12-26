#pragma once
/* What the RTL8125B's descriptors say about checksums. Pure code, tested by tests/eth_checksum_driver.cpp. Bits after Linux
 * v6.18 (r8169_main.c). */
#include <stdint.h>

namespace malum::rtl8125 {

/* ifnet_set_offload() and mbuf_get_csum_requested() use the same bits. */
constexpr uint32_t kCsumIp = 0x01u, kCsumTcp = 0x02u, kCsumUdp = 0x04u, kCsumTcp6 = 0x20u, kCsumUdp6 = 0x40u;
constexpr uint32_t kCsumAll = kCsumIp | kCsumTcp | kCsumUdp | kCsumTcp6 | kCsumUdp6;

/* Second word of a frame to send */
constexpr uint32_t kTxUdp = 1u << 31, kTxTcp = 1u << 30, kTxIpv4 = 1u << 29, kTxIpv6 = 1u << 28;
constexpr uint32_t kTxTransportShift = 18u;
/* The chip goes wrong with checksums of frames that have to be padded. */
constexpr uint32_t kTxShortest = 60u;

/* The word that has the chip do what `requested` asks for, for a frame that begins at `f`; 0: it cannot, or nothing is asked. */
constexpr uint32_t tx_checksum(const uint8_t *f, uint32_t len, uint32_t requested) noexcept {
    requested &= kCsumAll;
    if (requested == 0u || len < kTxShortest) return 0u;
    const uint32_t type = static_cast<uint32_t>(f[12]) << 8 | f[13];
    if (type == 0x0800u) {
        const uint32_t header = (f[14] & 0xfu) * 4u, protocol = f[23];
        if (f[14] >> 4 != 4u || header < 20u || 14u + header + 8u > len) return 0u;
        const uint32_t at = (14u + header) << kTxTransportShift;
        if (requested & kCsumTcp) return protocol == 6u ? kTxIpv4 | kTxTcp | at : 0u;
        if (requested & kCsumUdp) return protocol == 17u ? kTxIpv4 | kTxUdp | at : 0u;
        return requested == kCsumIp ? kTxIpv4 : 0u;
    }
    if (type == 0x86ddu) { /* only without extension headers */
        const uint32_t at = 54u << kTxTransportShift;
        if ((requested & kCsumTcp6) != 0u && f[20] == 6u) return kTxIpv6 | kTxTcp | at;
        if ((requested & kCsumUdp6) != 0u && f[20] == 17u) return kTxIpv6 | kTxUdp | at;
    }
    return 0u;
}

/* What mbuf_set_csum_performed() takes, with the value 0xffff */
constexpr uint32_t kDidIp = 0x0100u, kIpGood = 0x0200u, kDidData = 0x0400u, kPseudoHeader = 0x0800u;

/* From the first word of a received frame: which checksums the chip has found right. The others are left to software. Only the
 * error bit of the frame's own protocol means something: frames with TCP have that of UDP set. */
constexpr uint32_t rx_checksum(uint32_t status) noexcept {
    const bool tcp = (status >> 17 & 3u) == 1u, udp = (status >> 17 & 3u) == 2u,
               other = (status >> 17 & 3u) == 3u;
    if ((!tcp && !udp && !other) || (status & 1u << 16) != 0u) return 0u;
    const bool data = (tcp && (status & 1u << 14) == 0u) || (udp && (status & 1u << 15) == 0u);
    return kDidIp | kIpGood | (data ? kDidData | kPseudoHeader : 0u);
}

} // namespace malum::rtl8125
