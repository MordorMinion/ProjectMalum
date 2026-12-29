/* What the RK3588's 2D engine may be asked for (rga_rk3588.hpp); tests/test_rga_picture.py */
#include "rga_rk3588.hpp"

#include <cstdio>

using malum::rga::Picture;
using malum::rga::possible;

static constexpr Picture kFrom{0x100000u, 0x3ed800u, 2816u}, kTo{0x800000u, 0xc00000u, 3840u};
static_assert(possible(kFrom, kTo, 1920u, 1080u));
static_assert(possible({0u, 0u, 160u}, {0u, 0u, 256u}, 128u, 128u) &&
              !possible({0u, 0u, 160u}, {0u, 0u, 256u}, 124u, 128u));
static_assert(!possible(kFrom, kTo, 1922u, 1080u) && !possible(kFrom, kTo, 1920u, 1079u) &&
              !possible(kFrom, kTo, 1920u, 126u));
static_assert(!possible({kFrom.luma, kFrom.chroma, 2384u}, kTo, 1920u, 1080u),
              "rows of the source too short");
static_assert(!possible(kFrom, {kTo.luma, kTo.chroma, 3824u}, 1920u, 1080u), "rows of the picture too short");
static_assert(!possible({kFrom.luma + 8u, kFrom.chroma, kFrom.stride}, kTo, 1920u, 1080u));
static_assert(!possible(kFrom, {kTo.luma, kTo.chroma + 4u, kTo.stride}, 1920u, 1080u));
static_assert(!possible({0u, 0u, 1u << 17}, {0u, 0u, 1u << 18}, 1920u, 1080u),
              "more than the register has room for");
static_assert(!possible({0u, 0u, 16384u}, {0u, 0u, 16384u}, 8132u, 1080u) && !possible(kFrom, kTo, 0u, 0u));

int main() {
    std::puts("ok");
}
