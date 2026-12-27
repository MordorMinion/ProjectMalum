/* What mpp_malum.c has for programs besides MPP's own interface. SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Before anything of MPP's. False: this machine has no decoder, or the program may not use it. */
bool malum_video_start(void);
/* An IOSurface (IOSurfaceGetID) as a buffer of the decoder: MppBufferInfo's fd, with MPP_BUFFER_TYPE_EXT_DMA; -1 if that fails. It
 * has to stay until MPP has no reference to it any more. */
int malum_video_import(uint32_t surface, size_t *size);
void malum_video_release(int handle);
