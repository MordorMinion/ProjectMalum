#pragma once
/* The first of the RK3588's two RGA3 cores, a 2D engine, for one thing: pictures of the video decoder with 10 bits, four of which lie
 * in five bytes, become pictures with 16 bits for each, the ten at the top, as macOS has them. */

#include <stdint.h>

namespace malum::rga {

/* All addresses are those of the caller's space in the IOMMU. */
struct Picture {
    uint32_t luma, chroma, stride; /* multiples of 16 */
};

/* The size in pixels: a multiple of 4 by a multiple of 2 */
constexpr bool possible(const Picture &from, const Picture &to, uint32_t width, uint32_t height) noexcept {
    const uint32_t all = from.luma | from.chroma | from.stride | to.luma | to.chroma | to.stride;
    return all % 16u == 0u && width % 4u == 0u && height % 2u == 0u && width >= 128u && height >= 128u &&
           width <= 8128u && height <= 8128u && from.stride >= width / 4u * 5u && from.stride < 1u << 17 &&
           to.stride >= width * 2u && to.stride < 1u << 19;
}

/* The decoder's outer power domains have to be on. False: there is no such core, or it does not start. */
bool start() noexcept;
/* False: after a picture that went wrong it does not stop, so it may still write to the memory. It is tried again each time. */
bool quiet() noexcept;
/* `directory`: where the first of the tables is of the caller's space. Returns when the picture is done; false if it failed, then see
 * quiet(). One call at a time. */
bool unpack(uint64_t directory, const Picture &from, const Picture &to, uint32_t width,
            uint32_t height) noexcept;

} // namespace malum::rga
