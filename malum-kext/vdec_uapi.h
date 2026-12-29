/* The calls of the RK3588's video decoders: those of VDPU381 (rk3588_vdec_uapi.h), and what this port has beside them, the AV1 decoder
 * VDPU981 and the 2D engine for pictures with 10 bits. All see the same buffers at the same addresses.
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#include "rk3588_vdec_uapi.h"

#define VDEC_ACCELERATOR "MalumAccelerator"

enum vdec_more_calls {
    VDEC_UNPACK = VDEC_CALLS, /* in: vdec_unpack. Returns when the picture is done */
    VDEC_AV1_OPEN, /* out: vdec_info of the AV1 decoder. Before the first VDEC_AV1_RUN; again does no harm */
    VDEC_AV1_RUN   /* in: vdec_av1_job, out: vdec_av1_result. Returns when the picture is done */
};

/* A picture with 10 bits, 4:2:0 in two planes, as the decoder writes it, to one with 16 bits for each, the ten at the top. Addresses are
 * those of vdec_buffer, strides are in bytes, and both are multiples of 16; the size is a multiple of 4 by a multiple of 2, 128 to 8128.
 * kIOReturnUnsupported: this machine cannot, or not this size. */
struct vdec_unpack {
    uint32_t from_luma, from_chroma, from_stride;
    uint32_t to_luma, to_chroma, to_stride;
    uint32_t width, height;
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
