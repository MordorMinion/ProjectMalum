/* hdmi_rk3588.hpp: the refresh rate that a counted pixel clock means. */
#include "hdmi_rk3588.hpp"

#include <cstdio>

int main() {
    using malum::display::hdmi::refresh_mhz;
    struct {
        uint32_t khz, h, v, mhz;
    } const known[] = {
        {148500, 2200, 1125, 60000},  {148352, 2200, 1125, 59940}, {74248, 1650, 750, 60000},
        {74176, 1650, 750, 59940},    {74248, 1980, 750, 50000},   {241500, 2720, 1481, 59950},
        {297000, 2200, 1125, 120000}, {27000, 864, 625, 50000},    {319750, 3520, 1525, 59565},
        {0, 2200, 1125, 0},           {148500, 0, 1125, 0},
    };
    int failed = 0;
    for (const auto &k : known)
        if (const uint32_t got = refresh_mhz(k.khz, k.h, k.v); got != k.mhz)
            std::printf("FAIL %u kHz, %u x %u: %u, not %u\n", k.khz, k.h, k.v, got, k.mhz), failed = 1;
    if (!failed) std::puts("ok");
    return failed;
}
