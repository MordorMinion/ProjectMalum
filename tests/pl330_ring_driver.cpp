/* Runs the DMA programs of pl330_ring.hpp in a small model of the PL330 and checks every address they load. */
#include "pl330_ring.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace malum::pl330;

#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            std::printf("line %d: %s\n", __LINE__, #x);                                                      \
            std::exit(1);                                                                                    \
        }                                                                                                    \
    } while (0)

struct Model {
    uint32_t source = 0, control = 0, destination = 0, counter[2] = {}, pc = 0;
    std::vector<uint32_t> loads, writes;
    unsigned requests = 0, stores = 0, flushes = 0;

    void run(const Program &p, size_t want, uint32_t request) {
        const auto at = [&](uint32_t i) {
            CHECK(i < p.size);
            return static_cast<uint32_t>(p.bytes[i]);
        };
        bool loaded = false, waited = false;
        while (stores < want) {
            const uint32_t op = at(pc);
            if (op == 0xbcu) {
                uint32_t v = 0;
                for (uint32_t i = 0; i < 4u; ++i)
                    v |= at(pc + 2u + i) << (8u * i);
                const uint32_t reg = at(pc + 1u);
                CHECK(reg < 3u);
                (reg == 0u ? source : reg == 1u ? control : destination) = v;
                pc += 6u;
            } else if (op == 0x35u) {
                CHECK(at(pc + 1u) == request << 3);
                ++flushes;
                pc += 2u;
            } else if (op == 0x20u || op == 0x22u) {
                counter[op >> 1 & 1u] = at(pc + 1u);
                pc += 2u;
            } else if (op == 0x32u) {
                CHECK(at(pc + 1u) == request << 3 && !waited);
                waited = true;
                ++requests;
                pc += 2u;
            } else if (op == 0x04u) {
                CHECK(waited && !loaded);
                loads.push_back(source);
                source += ((control >> 4 & 15u) + 1u) << (control >> 1 & 7u);
                loaded = true;
                pc += 1u;
            } else if (op == 0x2bu) {
                CHECK(at(pc + 1u) == request << 3 && loaded);
                loaded = waited = false;
                ++stores;
                pc += 2u;
            } else if (op == 0x27u) { /* the other way: from the FIFO into memory */
                CHECK(at(pc + 1u) == request << 3 && waited && !loaded);
                loaded = true;
                pc += 2u;
            } else if (op == 0x08u) {
                CHECK(loaded);
                writes.push_back(destination);
                destination += ((control >> 18 & 15u) + 1u) << (control >> 15 & 7u);
                loaded = waited = false;
                ++stores;
                pc += 1u;
            } else if (op == 0x38u || op == 0x3cu) { /* a loop with a count */
                uint32_t &c = counter[op >> 2 & 1u];
                if (c != 0u) {
                    --c;
                    pc -= at(pc + 1u);
                } else {
                    pc += 2u;
                }
            } else {
                CHECK(op == 0x2cu); /* without one: 0x28 is an undefined instruction on the RK3588 */
                pc -= at(pc + 1u);
            }
        }
    }
};

static void check(uint32_t bytes, uint32_t start) {
    constexpr uint32_t ring = 0x50400000u, fifo = 0xfddf0024u;
    Program p{};
    CHECK(ring_program(p, ring, bytes, start, fifo, 2u));
    Model m;
    const uint32_t rounds = 3u * bytes / kBurstBytes + 5u;
    m.run(p, rounds, 2u);
    CHECK(m.destination == fifo && m.flushes == 1u && m.requests == rounds);
    CHECK((m.control & 1u) != 0u && (m.control & 1u << 14) == 0u); /* only the source counts up */
    CHECK((m.control >> 4 & 15u) == (m.control >> 18 & 15u) &&
          (m.control >> 1 & 7u) == (m.control >> 15 & 7u));
    for (uint32_t i = 0; i < rounds; ++i)
        CHECK(m.loads[i] == ring + (start + i * kBurstBytes) % bytes);
}

void check_receive(uint32_t bytes, uint32_t start) {
    constexpr uint32_t ring = 0x50440000u, fifo = 0xfe470028u;
    Program p{};
    CHECK(ring_program(p, ring, bytes, start, fifo, 1u, true));
    Model m;
    const uint32_t rounds = bytes / kBurstBytes * 2u + 3u;
    m.run(p, rounds, 1u);
    CHECK(m.source == fifo && m.loads.empty() && m.requests == rounds);
    CHECK((m.control & 1u) == 0u && (m.control >> 14 & 1u) == 1u); /* only the destination counts up */
    for (uint32_t i = 0; i < rounds; ++i)
        CHECK(m.writes[i] == ring + (start + i * kBurstBytes) % bytes);
}

int main() {
    for (const uint32_t start : {0u, 32u, 49152u, 98272u})
        check_receive(98304u, start);
    for (const uint32_t bytes : {32u, 64u, 8192u, 8224u, 98304u, 2097152u})
        for (const uint32_t start : {0u, 32u, bytes / 64u * 32u, bytes - 32u})
            if (start < bytes) check(bytes, start);
    Program p{};
    CHECK(!ring_program(p, 0u, 0u, 0u, 0u, 2u) && !ring_program(p, 0u, 100u, 0u, 0u, 2u));
    CHECK(!ring_program(p, 0u, 64u, 64u, 0u, 2u) && !ring_program(p, 0u, 64u, 8u, 0u, 2u));

    CHECK(kill(3u).inst0 == 0x00010301u && go(3u, 0x50420000u).inst0 == 0x03a20000u &&
          go(3u, 5u).inst1 == 5u);

    CHECK(rockchip_pll_hz(0xc6u, 0x42u, 0u) == 1188000000u); /* the GPLL as the bootloader leaves it */
    CHECK(rockchip_pll_hz(0x106u, 0x82u, 0x24ddu) / 100u ==
          7864319u); /* Linux' audio PLL: k = 9437, 9 Hz short */
    CHECK(rockchip_pll_hz(0u, 1u, 0u) == 0u && rockchip_pll_hz(1u, 0u, 0u) == 0u);
    uint32_t m = 0u, n = 0u;
    for (const uint32_t rate : {32000u, 44100u, 48000u}) {
        CHECK(fraction(rate * 128u, 1188000000u, m, n));
        CHECK(static_cast<uint64_t>(m) * 1188000000u == static_cast<uint64_t>(n) * rate * 128u);
    }
    CHECK(fraction(6144000u, 1188000000u, m, n) && m == 64u && n == 12375u);
    CHECK(!fraction(48000001u, 1188000000u, m, n) && !fraction(594000000u, 1188000000u, m, n));
    std::puts("ok");
    return 0;
}
