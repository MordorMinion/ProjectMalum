#pragma once
/* The memory of an IOSurface, or of a program, as a buffer for the GPU. */

#include "mali_uapi.h"
#include <stdint.h>

#include "vma2_kpi.hpp"

namespace malum::mali {

struct Surface {
    IOSurface *surface; /* null: memory of a program, or borrowed */
    IOMemoryDescriptor *memory;
    uint64_t size;
    bool read_only;
    bool borrowed; /* made by memory_borrow() */
};

/* Take the surface with the number `id` that the process `pid` made or uses: it stays, and its pages stay in place, until
 * surface_close(). False when that process may not use it, or its memory does not consist of whole pages. */
bool surface_open(uint32_t id, uint32_t pid, Surface &out) noexcept;
/* Whole pages of the program that calls, likewise. read_only: it cannot write them, and the GPU must not. */
bool memory_open(uint64_t address, uint64_t size, bool read_only, Surface &out) noexcept;
/* Cleared memory of macOS's, which gets it back with surface_close(). The CPU maps it `cached` or write-combined. It may take
 * a while: macOS pages others out when it has none free. */
bool memory_borrow(uint64_t size, bool cached, Surface &out) noexcept;
void surface_close(Surface &surface) noexcept;
/* The same for a surface that the kernel already has */
bool surface_hold(IOSurface *surface, Surface &out) noexcept;
/* The physically contiguous piece at `offset` */
bool surface_piece(const Surface &surface, uint64_t offset, uint64_t &pa, uint64_t &size) noexcept;

/* MALI_SURFACE_WRITING and MALI_SURFACE_WAIT (mali_writing.hpp) for the program that calls. */
IOReturn surface_writing(uintptr_t owner, uint32_t surface, mali_writing_step step) noexcept;
IOReturn surface_wait(const uint32_t *surfaces, uint32_t count, uint32_t timeout_us) noexcept;
void surface_writer_gone(uintptr_t owner) noexcept;
/* The display shows this surface, and before it reads one it waits as long as the GPU writes to it. */
void surface_displayed(uint32_t surface) noexcept;

} // namespace malum::mali
