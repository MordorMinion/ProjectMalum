/* What mpp_malum.c has for programs besides MPP's own interface. SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Before anything of MPP's. False: this machine has no decoder, or the program may not use it. */
bool malum_video_start(void);
/* An IOSurface (IOSurfaceGetID) as a buffer of the decoder: MppBufferInfo's fd, with MPP_BUFFER_TYPE_EXT_DMA; -1 if that fails. The
 * decoder's picture begins `offset` into it and has `size` bytes. `free` is called each time that MPP gives up a buffer with this fd;
 * until then the surface has to stay. */
int malum_video_import(uint32_t surface, uint32_t offset, size_t size, void (*free)(void *), void *arg);
void malum_video_release(int handle);
/* A picture with 10 bits in the buffer `from`, as the decoder writes it, to 16 bits for each, without the processor. `width` is a multiple
 * of 4, `height` of 2. False: the machine cannot, or not this one, and `to` may have anything in it. No caches are looked after. */
struct malum_picture {
    int handle;
    size_t luma, chroma, stride; /* where the planes are in the buffer, in bytes */
};
bool malum_video_unpack(const struct malum_picture *from, const struct malum_picture *to, size_t width,
                        size_t height);
