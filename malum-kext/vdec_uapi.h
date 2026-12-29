/* The calls of the RK3588's video decoders, VDPU381 (H.264, HEVC, VP9) and VDPU981 (AV1), for programs that know their registers.
 * A program has an address space of its own in the decoders' IOMMUs, with nothing in it but the buffers it made or imported.
 * Selectors of IOConnectCallStructMethod().
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>

/* A client of the accelerator service, with this type: macOS decodes in a process of its own, whose sandbox allows that, as for
 * MALI_ACCELERATOR in mali_uapi.h. */
#define VDEC_ACCELERATOR "MalumAccelerator"
#define VDEC_CLIENT_CLASS "IOAccelVideoUserClient"
#define VDEC_CLIENT_TYPE 0x56646563u /* 'Vdec' */

enum vdec_call {
    VDEC_INFO,           /* out: vdec_info */
    VDEC_BUFFER_CREATE,  /* in and out: vdec_buffer */
    VDEC_BUFFER_IMPORT,  /* in: vdec_import, out: vdec_buffer */
    VDEC_BUFFER_DESTROY, /* in: vdec_buffer, its handle */
    VDEC_RUN,            /* in: vdec_job, out: vdec_result. Returns when the picture is done */
    VDEC_UNPACK,         /* in: vdec_unpack. Returns when the picture is done */
    VDEC_AV1_OPEN, /* out: vdec_info of the AV1 decoder. Before the first VDEC_AV1_RUN; again does no harm */
    VDEC_AV1_RUN   /* in: vdec_av1_job, out: vdec_av1_result. Returns when the picture is done */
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
/* A picture with 10 bits, 4:2:0 in two planes, as the decoder writes it, to one with 16 bits for each, the ten at the top. Addresses are
 * those of vdec_buffer, strides are in bytes, and both are multiples of 16; the size is a multiple of 4 by a multiple of 2, 128 to 8128.
 * kIOReturnUnsupported: this machine cannot, or not this size. */
struct vdec_unpack {
    uint32_t from_luma, from_chroma, from_stride;
    uint32_t to_luma, to_chroma, to_stride;
    uint32_t width, height;
};
struct vdec_result {
    uint32_t status[VDEC_STATUS_COUNT]; /* the registers from 224 on */
    uint32_t microseconds, pad;
};

/* The registers from 0xfdc70000 on, as Rockchip's MPP makes them for "av1d_vdpu", with addresses of vdec_buffer. The first two are not
 * written. */
enum { VDEC_AV1_REGISTERS = 512 };
struct vdec_av1_job {
    uint32_t reg[VDEC_AV1_REGISTERS];
};
struct vdec_av1_result {
    uint32_t status; /* register 1 at the end: bit 12 is "done", bits 13 to 18 are errors */
    uint32_t microseconds;
};
