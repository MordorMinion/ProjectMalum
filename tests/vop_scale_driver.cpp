/* Checks vop_scale.hpp: against Linux's numbers, and that the last pixel shown is the last one there is. */
#include "display_modes.hpp"
#include "vop_scale.hpp"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>

using namespace malum::display;

#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            std::printf("line %d: %s\n", __LINE__, #x);                                                      \
            std::exit(1);                                                                                    \
        }                                                                                                    \
    } while (0)

/* Where the controller is in the picture after the last pixel of an axis, in 1/4096 or 1/65536 */
static void reaches_the_end(uint32_t from, uint32_t to) {
    const uint64_t factor = vop::scale_factor(from, to), one = from > to ? 4096u : 65536u;
    const uint64_t end = factor * (to - 1u);
    CHECK(end <= (from - 1u) * one &&
          end + (to - 1u) >= (from - 1u) * one); /* never behind it, and less than a step before */
}

int main() {
    vop::Scale s{};
    CHECK(vop::scale(1920, 1080, 1920, 1080, s) && s.region == 0u && s.factors == 0u &&
          (s.control & 0x33u) == 0u);
    CHECK(vop::scale(1280, 720, 1920, 1080, s) && (s.control & 0x33u) == 0x11u); /* both grow */
    CHECK((s.control >> 2 & 3u) == 2u && (s.control >> 6 & 3u) == 1u);
    CHECK((s.factors & 0xffffu) == (1279u * 65536u + 1918u) / 1919u - 1u);
    CHECK(vop::scale(2560, 1440, 1920, 1080, s) && (s.control & 0x33u) == 0x22u && s.region == 0u);
    CHECK(vop::scale(3840, 2160, 1920, 1080, s) && s.region == 1u << 8 && (s.control & 0x33u) == 0x02u);
    CHECK(s.factors >> 16 == 0u); /* half of the lines is all that is needed */
    CHECK(vop::scale(1280, 1024, 1920, 1080, s) && (s.control & 0x33u) == 0x11u);
    CHECK(!vop::scale(5000, 1080, 1920, 1080, s) && !vop::scale(1920, 1080, 1919, 1080, s) &&
          !vop::scale(100, 100, 1920, 1080, s));
    for (uint32_t from : {640u, 1024u, 1280u, 1600u, 1720u, 2048u, 2560u, 3840u})
        for (uint32_t to : {1280u, 1366u, 1920u, 2560u, 3440u})
            if (from != to) reaches_the_end(from, to);

    modes::ModeTable t{};
    t.build_scaled(1920, 1080, 60000, nullptr);
    CHECK(t.entries[0].width == 1920u && t.entries[0].preferred && t.count == 5u);
    bool larger = false, smaller = false;
    for (uint32_t i = 0; i < t.count; ++i) {
        const auto &e = t.entries[i];
        CHECK(e.width * 9u == e.height * 16u && e.refresh_mhz == 60000u && e.width <= 2560u);
        larger |= e.width == 2560u;
        smaller |= e.width == 1280u;
        for (uint32_t k = 0; k < i; ++k)
            CHECK(t.entries[k].width != e.width);
    }
    CHECK(larger && smaller);
    t.build_scaled(3440, 1440, 59970, nullptr); /* only what has its shape */
    CHECK(t.count == 3u && t.entries[1].width == 2560u && t.entries[2].width == 1720u &&
          t.entries[1].refresh_mhz == 59970u);
    std::puts("ok");
}
