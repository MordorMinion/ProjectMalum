/* Checks eth_checksum.hpp with frames made here. */
#include "eth_checksum.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace malum::rtl8125;

#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            std::printf("line %d: %s\n", __LINE__, #x);                                                      \
            std::exit(1);                                                                                    \
        }                                                                                                    \
    } while (0)

static std::vector<uint8_t> v4(uint8_t words, uint8_t protocol, size_t size = 100) {
    std::vector<uint8_t> f(size);
    f[12] = 0x08, f[14] = static_cast<uint8_t>(0x40u | words), f[23] = protocol;
    return f;
}
static std::vector<uint8_t> v6(uint8_t next) {
    std::vector<uint8_t> f(100);
    f[12] = 0x86, f[13] = 0xdd, f[14] = 0x60, f[20] = next;
    return f;
}
static uint32_t ask(const std::vector<uint8_t> &f, uint32_t what) {
    return tx_checksum(f.data(), static_cast<uint32_t>(f.size()), what);
}

int main() {
    /* the transport header begins behind the IP header, options included */
    CHECK(ask(v4(5, 6), kCsumIp | kCsumTcp) == (1u << 29 | 1u << 30 | 34u << 18));
    CHECK(ask(v4(8, 6), kCsumTcp) == (1u << 29 | 1u << 30 | 46u << 18));
    CHECK(ask(v4(5, 17), kCsumUdp) == (1u << 29 | 1u << 31 | 34u << 18));
    CHECK(ask(v4(5, 1), kCsumIp) == 1u << 29);
    CHECK(ask(v6(6), kCsumTcp6) == (1u << 28 | 1u << 30 | 54u << 18));
    CHECK(ask(v6(17), kCsumUdp6) == (1u << 28 | 1u << 31 | 54u << 18));
    /* what the chip cannot do is left to software */
    CHECK(ask(v4(5, 6, 59), kCsumTcp) == 0u); /* to be padded */
    CHECK(ask(v4(5, 6, 60), kCsumTcp) != 0u);
    CHECK(ask(v4(5, 17), kCsumTcp) == 0u);     /* another protocol than announced */
    CHECK(ask(v4(4, 6), kCsumTcp) == 0u);      /* a header that is too short */
    CHECK(ask(v4(15, 6, 80), kCsumTcp) == 0u); /* one that leaves no room */
    CHECK(ask(v6(0), kCsumTcp6) == 0u);        /* extension headers */
    CHECK(ask(v4(5, 6), 0u) == 0u && ask(v4(5, 6), 0x1000u) == 0u);
    std::vector<uint8_t> vlan(100);
    vlan[12] = 0x81;
    CHECK(ask(vlan, kCsumTcp) == 0u);
    /* received */
    constexpr uint32_t kIp = kDidIp | kIpGood, kBoth = kIp | kDidData | kPseudoHeader;
    CHECK(rx_checksum(1u << 17) == kBoth && rx_checksum(2u << 17) == kBoth);
    CHECK(rx_checksum(0u) == 0u && rx_checksum(3u << 17) == kIp);
    CHECK(rx_checksum(1u << 17 | 1u << 14) == kIp && rx_checksum(2u << 17 | 1u << 15) == kIp);
    CHECK(rx_checksum(0x340285eeu) == kBoth); /* as measured, TCP */
    CHECK(rx_checksum(2u << 17 | 1u << 14) == kBoth);
    CHECK(rx_checksum(1u << 17 | 1u << 16) == 0u);
    std::puts("ok");
}
