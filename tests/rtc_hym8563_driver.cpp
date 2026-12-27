// SPDX-License-Identifier: MIT
/* The clock chip's driver on a chip made of memory: every day from 2000 to 2099, and the chip's faults. */
#include "../malum-kext/rtc_hym8563.hpp"
#include <cstdio>
#include <ctime>

struct Bus {
    uint8_t reg[16] = {0, 0, 0x80};
    int reads = 0, fail_at = -1, minute_at = -1;
    bool read(uint8_t device, uint8_t r, uint8_t &v) noexcept {
        if (device != 0x51 || reads++ == fail_at) return false;
        if (reads == minute_at) reg[2] = 0, reg[3]++; /* the chip goes on while it is read */
        v = reg[r];
        return true;
    }
    bool write(uint8_t device, uint8_t r, uint8_t v) noexcept {
        reg[r] = v;
        return device == 0x51;
    }
};
using Chip = malum::rtc::Hym8563<Bus>;
#define CHECK(x)                                                                                             \
    if (!(x)) return printf("line %d: %s\n", __LINE__, #x), 1

int main() {
    Bus bus;
    Chip chip{bus};
    uint32_t t = 0;
    CHECK(chip.read(t) == Chip::Is::Stopped); /* as it is after a power cut */
    for (uint32_t day = 10957; day <= 47481; day++) {
        const uint32_t epoch = day * 86400u + day * 7919u % 86400u;
        const time_t as = epoch;
        struct tm tm;
        gmtime_r(&as, &tm);
        CHECK(chip.write(epoch) && bus.reg[0] == 0);
        CHECK(chip.read(t) == Chip::Is::Right && t == epoch);
        CHECK(bus.reg[8] == (tm.tm_year - 100) / 10 * 16 + tm.tm_year % 10 && bus.reg[6] == tm.tm_wday);
        CHECK(bus.reg[7] == (tm.tm_mon + 1) / 10 * 16 + (tm.tm_mon + 1) % 10);
    }
    CHECK(!chip.write(946684799u) && !chip.write(4102444800u)); /* 1999, 2100 */

    CHECK(chip.write(1798300859u));   /* second 59 */
    bus.reads = 0, bus.minute_at = 2; /* the next minute begins after the seconds were read */
    CHECK(chip.read(t) == Chip::Is::Right && t == 1798300860u);
    bus.reg[7] = 0x13;
    CHECK(chip.read(t) == Chip::Is::Stopped);
    bus.reg[7] = 0x0b;
    CHECK(chip.read(t) == Chip::Is::Stopped);
    bus.reads = 0, bus.fail_at = 3;
    CHECK(chip.read(t) == Chip::Is::Silent);
    puts("ok");
    return 0;
}
