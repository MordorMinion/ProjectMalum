// SPDX-License-Identifier: MIT
/* malum-kext/watchdog_rk3588.hpp with a watchdog that is made up; tests/test_watchdog_rk3588.py */
#include "watchdog_rk3588.hpp"

#include <cstdio>
#include <cstring>

using namespace malum::watchdog;

struct Dog {
    uint32_t control = 0x8u, range = 0u, counter = 0xffffu, writes = 0u;
    bool clocked = true;
    uint32_t rd32(uint32_t at) const {
        return at == kControl ? control : at == kRange ? range : at == kCounter ? counter : 0u;
    }
    void wr32(uint32_t at, uint32_t value) {
        ++writes;
        if (at == kControl) control = value | (control & kCounts); /* only a reset clears it */
        if (at == kRange) range = value & 15u;
        if (at == kRestart && value == kFeed) counter = (0x10000u << range) - 1u;
    }
    void tick() {
        if (clocked && (control & kCounts)) counter -= 24000u;
    }
};

int main() {
    Dog dog;
    const char *off = arm(dog, [&] { dog.tick(); });
    if (off || dog.control != 0x9u || dog.range != 15u || dog.counter != 0x7fffffffu - 24000u)
        return puts("a fresh one"), 1;
    /* 89 s at 24 MHz, and room for many periods */
    if (0x7fffffffu / 24000000u != 89u || 89000u / kPeriodMs < 10u) return puts("the time"), 1;

    Dog other;
    other.control = 0x9u;
    off = arm(other, [&] { other.tick(); });
    if (!off || !strstr(off, "somebody else") || other.writes != 0u)
        return puts("one that counts already is left alone"), 1;

    Dog late; /* with an interrupt first there would be no reset */
    late.control = 0xau;
    if (arm(late, [&] { late.tick(); }) || late.control != 0x9u) return puts("the interrupt"), 1;

    Dog still;
    still.clocked = false;
    off = arm(still, [&] { still.tick(); });
    if (!off || !strstr(off, "does not count")) return puts("without a clock"), 1;
    return 0;
}
