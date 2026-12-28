#pragma once
/* macOS's own picture on the screen, without a copy of it. The display controller reads its frames through an IOMMU, so
 * a frame's pages can be those of the window server's surface. The pointer has to be drawn into the picture: the pages
 * with its rows stay the frame's own, and only those rows are copied. Without I/O, for tests/vop_direct_driver.cpp. */

#include <stdint.h>

namespace malum::vop {

constexpr uint32_t kDirectPage = 0x1000u;

/* The pages [begin, end) of a frame, in bytes from its start, and the rows [first, last) that have pixels in them. */
struct Band {
    uint32_t begin, end, first, last;
};

/* The band with the rows [top, bottom) of a picture; `stride` and `height` are not 0. */
constexpr Band band(uint32_t top, uint32_t bottom, uint32_t stride, uint32_t height) noexcept {
    if (bottom > height) bottom = height;
    if (top >= bottom) return {};
    const uint32_t begin = top * stride / kDirectPage * kDirectPage;
    const uint32_t end = (bottom * stride + kDirectPage - 1u) / kDirectPage * kDirectPage;
    const uint32_t last = (end + stride - 1u) / stride;
    return {begin, end, begin / stride, last < height ? last : height};
}

} // namespace malum::vop
