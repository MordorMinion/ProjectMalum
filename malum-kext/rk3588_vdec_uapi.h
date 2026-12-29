/* The calls of the RK3588's video decoder VDPU381 (H.264, HEVC, VP9), for programs that know its registers.
 * A program has an address space of its own in the decoder's memory unit, with nothing in it but the buffers it made or imported.
 * Selectors of IOConnectCallStructMethod().
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>

/* A client of the accelerator service, with this type: macOS decodes in a process of its own, whose sandbox allows that, as for
 * MALI_ACCELERATOR in mali_uapi.h. */
#define VDEC_CLIENT_CLASS "IOAccelVideoUserClient"
#define VDEC_CLIENT_TYPE 0x56646563u /* 'Vdec' */

enum vdec_call {
    VDEC_INFO,           /* out: vdec_info */
    VDEC_BUFFER_CREATE,  /* in and out: vdec_buffer */
    VDEC_BUFFER_IMPORT,  /* in: vdec_import, out: vdec_buffer */
    VDEC_BUFFER_DESTROY, /* in: vdec_buffer, its handle */
    VDEC_RUN,            /* in: vdec_job, out: vdec_result. Returns when the picture is done */
    VDEC_CALLS           /* from here on: others */
};

struct vdec_info {
    uint32_t hardware; /* register 0 */
    uint32_t mhz;      /* of the core's clock */
};

enum { VDEC_CACHED = 1 }; /* the program maps it cached and looks after the caches */
/* IOConnectMapMemory64() with the handle as the type maps it, write-combined unless VDEC_CACHED was asked for */
struct vdec_buffer {
    uint32_t handle, flags;
    uint64_t size;
    uint32_t address; /* for the registers */
    uint32_t pad;
};

/* An IOSurface that the program made or uses, by its number (IOSurfaceGetID) */
struct vdec_import {
    uint32_t surface, pad;
};

/* The registers 8 to 223 and 256 to 279 from 0xfdc38100 on, as Rockchip's MPP makes them for "vdpu34x", with addresses of
 * vdec_buffer in place of its file descriptors. The others are not written. */
enum { VDEC_REGISTERS = 280, VDEC_FIRST = 8, VDEC_START = 10, VDEC_STATUS = 224, VDEC_STATUS_COUNT = 32 };
struct vdec_job {
    uint32_t reg[VDEC_REGISTERS];
};
struct vdec_result {
    uint32_t status[VDEC_STATUS_COUNT]; /* the registers from 224 on */
    uint32_t microseconds, pad;
};
