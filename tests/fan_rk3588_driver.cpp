/* Checks malum-kext/fan_rk3588.hpp. Built and started by test_fan_control.py. */
#include "fan_rk3588.hpp"

#include <cstdio>
#include <initializer_list>

using namespace malum::fanctl;

namespace {

int g_fails = 0;
void check(bool ok, const char *what) {
    if (ok) return;
    std::printf("FAIL %s\n", what);
    ++g_fails;
}

} // namespace

int main() {
    /* the points of Linux' table, and halfway between two */
    check(reading(285u).millic == 25000u && reading(350u).millic == 85000u, "the table's points");
    check(reading(317u).millic == 54538u && reading(372u).millic == 104555u, "between two points");
    check(reading(0xfffffe00u | 285u).millic == 25000u, "only nine bits are the code");
    check(reading(230u).ok && reading(230u).millic == 0u, "below 0 C");
    for (const uint32_t code : {0u, 215u, 395u, 511u})
        check(!reading(code).ok, "a sensor that does not measure");
    for (uint32_t code = 217u; code < 395u; ++code)
        check(reading(code).ok && reading(code).millic >= reading(code - 1u).millic, "rises with the code");

    check(hottest({300u, 301u, 299u, 298u, 310u, 305u, 290u}).millic == reading(310u).millic, "the hottest");
    check(!hottest({300u, 301u, 299u, 298u, 310u, 0u, 290u}).ok, "one of them does not measure");

    check(started(75u, 0u) == 255u && started(75u, 255u) == 75u && started(75u, 75u) == 75u, "from rest");
    check(started(0u, 0u) == 0u && started(0u, 75u) == 0u, "to rest");
    return g_fails != 0;
}
