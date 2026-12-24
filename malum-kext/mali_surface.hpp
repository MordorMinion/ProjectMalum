#pragma once
/* The memory of an IOSurface as a buffer for the GPU. */

#include <stdint.h>

#include "vma2_kpi.hpp"

namespace ravyn::mali {

struct Surface {
    IOSurface *surface;
    IOMemoryDescriptor *memory;
    uint64_t size;
};

/* Take the surface with the number `id` that the process `pid` made or uses: it stays, and its pages stay in place, until
 * surface_close(). False when that process may not use it, or its memory does not consist of whole pages. */
bool surface_open(uint32_t id, uint32_t pid, Surface &out) noexcept;
void surface_close(Surface &surface) noexcept;
/* The physically contiguous piece at `offset` */
bool surface_piece(const Surface &surface, uint64_t offset, uint64_t &pa, uint64_t &size) noexcept;

} // namespace ravyn::mali
