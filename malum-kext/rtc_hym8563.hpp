// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* The clock chip HYM8563, a PCF8563 by another maker: seconds to years as decimal digits, in UTC as Linux keeps it. The registers
 * are those of the PCF8563, not compared with its data sheet yet (docs/rk3588/licensing.md). */
namespace malum::rtc {

/* Days since 1970 of a date from 2000 to 2099, where every fourth year has a 29 February. */
constexpr uint32_t days_since_1970(uint32_t year, uint32_t month, uint32_t day) noexcept {
    constexpr uint16_t before[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    const uint32_t n = year - 2000u;
    return 10957u + n * 365u + (n + 3u) / 4u + before[month - 1u] + (month > 2u && n % 4u == 0u ? 1u : 0u) +
           day - 1u;
}

/* `Bus`: read(device, register, value) and write(device, register, value), false on an error */
template <typename Bus> class Hym8563 {
  public:
    Bus &bus;

    enum class Is { Right, Stopped, Silent };

    /* Stopped: it was without power, or holds no date. */
    Is read(uint32_t &epoch) noexcept {
        for (uint32_t tries = 0; tries < 3u; ++tries) {
            uint8_t v[7], again = 0u;
            for (uint8_t i = 0; i < 7u; ++i)
                if (!bus.read(kDevice, static_cast<uint8_t>(kSeconds + i), v[i])) return Is::Silent;
            if (!bus.read(kDevice, kSeconds, again)) return Is::Silent;
            if (v[0] & kLost) return Is::Stopped;
            if ((again & 0x7fu) < v[0]) continue; /* a minute went by in between */
            const uint32_t second = digits(v[0], 0x7fu), minute = digits(v[1], 0x7fu),
                           hour = digits(v[2], 0x3fu), day = digits(v[3], 0x3fu), month = digits(v[5], 0x1fu),
                           year = digits(v[6], 0xffu);
            if (second > 59u || minute > 59u || hour > 23u || day < 1u || day > 31u || month < 1u ||
                month > 12u || year > 99u)
                return Is::Stopped;
            epoch = ((days_since_1970(2000u + year, month, day) * 24u + hour) * 60u + minute) * 60u + second;
            return Is::Right;
        }
        return Is::Silent;
    }

    bool write(uint32_t epoch) noexcept {
        const uint32_t days = epoch / 86400u, seconds = epoch % 86400u;
        if (days < days_since_1970(2000u, 1u, 1u) || days > days_since_1970(2099u, 12u, 31u)) return false;
        uint32_t year = 2000u, month = 1u;
        while (year < 2099u && days >= days_since_1970(year + 1u, 1u, 1u))
            ++year;
        while (month < 12u && days >= days_since_1970(year, month + 1u, 1u))
            ++month;
        const uint32_t v[7] = {seconds % 60u,
                               seconds / 60u % 60u,
                               seconds / 3600u,
                               days - days_since_1970(year, month, 1u) + 1u,
                               (days + 4u) % 7u, /* 1 January 1970 was a Thursday */
                               month,
                               year - 2000u};
        bool ok = bus.write(kDevice, kControl, kStop);
        for (uint8_t i = 0; ok && i < 7u; ++i)
            ok = bus.write(kDevice, static_cast<uint8_t>(kSeconds + i),
                           static_cast<uint8_t>(v[i] / 10u << 4 | v[i] % 10u));
        return bus.write(kDevice, kControl, 0u) && ok;
    }

  private:
    static constexpr uint8_t kDevice = 0x51u, kControl = 0x00u, kStop = 1u << 5, kSeconds = 0x02u,
                             kLost = 0x80u;

    /* 100 and more for what is no number */
    static constexpr uint32_t digits(uint8_t value, uint8_t mask) noexcept {
        const uint32_t v = value & mask;
        return (v & 0xfu) > 9u ? 1000u : (v >> 4) * 10u + (v & 0xfu);
    }
};

} // namespace malum::rtc
