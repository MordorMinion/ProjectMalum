/* Runs malum-kext/vop_direct.hpp. Built and started by test_vop_direct.py. */
#include "vop_direct.hpp"

#include <cstdio>
#include <initializer_list>

using malum::vop::Band;
using malum::vop::band;
using malum::vop::kDirectPage;

namespace {

/* Every pixel of the asked rows is in the band's pages, and every pixel in those pages is in a row that gets copied. */
bool right(uint32_t top, uint32_t bottom, uint32_t stride, uint32_t height) {
    const Band b = band(top, bottom, stride, height);
    const uint32_t stop = bottom < height ? bottom : height;
    if (top >= stop) return b.begin == b.end && b.first == b.last;
    const uint32_t picture = stride * height, end = b.end < picture ? b.end : picture;
    return b.begin % kDirectPage == 0u && b.end % kDirectPage == 0u && b.begin <= top * stride &&
           b.end >= stop * stride && b.first * stride <= b.begin && b.last * stride >= end &&
           b.last <= height && top * stride - b.begin < kDirectPage && b.end - stop * stride < kDirectPage;
}

} // namespace

int main() {
    for (const uint32_t stride : {2560u, 4096u, 5120u, 5504u, 7680u, 15360u})
        for (const uint32_t height : {1u, 480u, 1080u, 2160u})
            for (uint32_t top = 0u; top <= height; top += top < 20u || top + 20u > height ? 1u : 37u)
                for (const uint32_t rows : {0u, 1u, 2u, 40u, 128u, 5000u})
                    if (!right(top, top + rows, stride, height)) {
                        std::printf("FAIL rows %u to %u, %u bytes each, of %u\n", top, top + rows, stride,
                                    height);
                        return 1;
                    }
    std::printf("ok\n");
    return 0;
}
