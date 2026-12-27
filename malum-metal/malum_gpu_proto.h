/*
 * Project Malum -- wire protocol between the WindowServer Metal plug-in (MalumV3DMetal, arm64e, freestanding) and the
 * GPU daemon (malum_gpud, arm64, Mesa v3d + the HakiOS/DarwinTV Metal-over-Gallium library).
 *
 * The plug-in sends rendering commands to one daemon. PRESENT replies with the damaged rectangle written
 * into MG_FB in the drawable's pixel format and at the shared row stride MG_FB_STRIDE. The plug-in copies it
 * back into the drawable.
 *
 * Everything is little-endian and naturally aligned; every payload begins with its struct, then the byte runs the
 * struct's *_len fields announce, in the order of the fields.
 * SPDX-License-Identifier: MIT
 */
#ifndef MALUM_GPU_PROTO_H
#define MALUM_GPU_PROTO_H
#include <stdint.h>

#define MG_SOCK                                                                                              \
    "/private/tmp/malum-gpu.sock" /* unused: WindowServer's sandbox refuses unix-socket connects (EPERM) */
/* The transport: two FIFOs, which the sandbox treats as files. The daemon keeps MG_REQ open read-write (so a client's
 * non-blocking write open succeeds exactly when the daemon runs) and answers on MG_REP. Every client begins with MG_HELLO,
 * which resets the daemon's state. */
#define MG_REQ "/private/tmp/malum-gpu.req"
#define MG_REP "/private/tmp/malum-gpu.rep"
#define MG_FB "/private/tmp/malum-gpu.fb"
#define MG_FB_STRIDE (4096u * 4u) /* bytes per row of the shared frame */
#define MG_FB_ROWS 2304u
#define MG_FB_SIZE ((size_t)MG_FB_STRIDE * MG_FB_ROWS)
#define MG_MAGIC 0x4d475055u /* 'MGPU' */

enum {
    MG_HELLO = 1, /* empty for legacy clients or uint32_t feature mask; accepted bits in mg_reply.draws */
    MG_PASS = 2,  /* a render pass begins on a target */
    MG_TEX = 3,   /* texture contents (new or changed) */
    MG_DRAW = 4,
    MG_PRESENT = 5, /* finish the queued work, answer with the damage rectangle */
    MG_REPLY = 6,
    MG_TEX_RELEASE = 7, /* uint64_t texture ID, when MG_CAP_TEX_RELEASE was accepted */
    MG_COPY = 8,        /* pixels from one texture to another, when MG_CAP_COPY was accepted */
    MG_SAMPLERS = 9,    /* the samplers of the draws that follow, when MG_CAP_SAMPLERS was accepted */
    MG_SURFACE = 10,    /* a target is an IOSurface: draw into its memory, when MG_CAP_SURFACE was accepted */
    MG_NEEDS = 11,      /* how much of its buffers does a pipeline read, when MG_CAP_NEEDS was accepted */
    MG_PIPELINE = 12,   /* what an unknown pipeline is made of, when MG_CAP_PIPELINE was accepted */
    MG_YCBCR = 13,      /* contents of a two-plane Y'CbCr texture, when MG_CAP_YCBCR was accepted */
    MG_MIPMAPS = 14,    /* uint64_t texture ID: make its smaller levels, when MG_CAP_MIPMAPS was accepted */
    MG_SHOWN =
        15, /* struct mg_surface: a texture is an IOSurface, to be read where it is; answered, status 0 if
                         * the daemon has it and otherwise MG_TEX brings the contents. When MG_CAP_SHOWN was accepted */
};

#define MG_CAP_TEX_RELEASE (1u << 0)
#define MG_CAP_COPY (1u << 1)
#define MG_CAP_RING (1u << 2)
#define MG_CAP_SAMPLERS (1u << 3)
#define MG_CAP_SURFACE (1u << 4)
#define MG_CAP_ANSWERED (1u << 5)
#define MG_CAP_NEEDS (1u << 6)
#define MG_CAP_PIPELINE (1u << 7)
#define MG_CAP_YCBCR (1u << 8)
#define MG_CAP_MIPMAPS (1u << 9)
#define MG_CAP_SHOWN (1u << 10)

/* macOS wakes both ends of a FIFO late and often: with the messages in it, plug-in and daemon spent most of a frame asleep
 * at the same time. When MG_CAP_RING was accepted, everything after MG_HELLO goes through a ring buffer in this file
 * instead: struct mg_ring, then MG_RING_SIZE bytes from offset MG_RING_DATA on. Messages are the same, padded to 16
 * bytes. MG_REQ stays open: its end tells the daemon that the client is gone, and one byte in it wakes the daemon, which
 * sets `sleeping` before it blocks. Whoever changes `sleeping` back to 0 decides whether there will be a byte. */
#define MG_RING "/private/tmp/malum-gpu.ring"
#define MG_RING_DATA 0x4000u
#define MG_RING_SIZE (32u << 20)
/* The longest one: a texture of 8192 x 8192 with 4 bytes a pixel, or half of that with 8, and its smaller levels */
#define MG_MAX_MESSAGE (344u << 20)
struct mg_ring {
    uint64_t head; /* bytes written so far, by the client */
    uint8_t pad1[120];
    uint64_t tail; /* bytes read so far, by the daemon */
    uint8_t pad2[120];
    uint32_t sleeping;
    uint8_t pad3[124];
    /* With MG_CAP_ANSWERED: the `seq` of the message whose answer is in MG_REP now. A client that watches it before it reads
     * need not be woken. */
    uint32_t answered;
    /* The answer to MG_NEEDS: for vertex and fragment buffers the bytes to send with MG_DRAW, from the bound offset */
    uint16_t needs[2][16];
    /* 1 from before the answer to MG_PRESENT until the GPU is done with that picture: it still reads the surfaces of
     * MG_SHOWN. Whoever waits for its end does so with __ulock_wait(MG_ULOCK_SHARED). */
    uint32_t reading;
};
/* xnu's bsd/sys/ulock.h: UL_COMPARE_AND_WAIT_SHARED, ULF_WAKE_ALL */
#define MG_ULOCK_SHARED 3u
#define MG_ULOCK_WAKE_ALL 0x100u
/* More of a buffer is only sent for vertex streams. CoreAnimation's filter for windows scaled to 77 % (iPad programs) looks its
 * weights up in a table of 6144 bytes; with 4096 a third of the pixels had none and were black. */
#define MG_MAX_CONSTANTS 16384u

struct mg_hdr {
    uint32_t magic, type, len, seq;
};

struct mg_pass {
    uint64_t id;
    uint32_t w, h, fmt, pitch;
    uint32_t load; /* MTLLoadAction: 0 dont care, 1 load, 2 clear */
    float clear[4];
    uint32_t
        init_len; /* bytes of initial contents of level 0 that follow, when the daemon has no such target */
    /* The mip level drawn into (w, h: of level 0) and how many the target has, 0 for one: older clients send 0. */
    uint16_t level, levels;
};

/* Before the first MG_PASS on it. MG_PRESENT then waits for the GPU and answers with an empty rectangle: the pixels are in
 * place. A daemon that cannot have the memory draws into its own, as without this message. */
struct mg_surface {
    uint64_t id;
    uint32_t surface, pid; /* IOSurfaceGetID() and the process that made it */
    uint32_t w, h, fmt, pitch;
};

struct mg_tex {
    uint64_t id;
    uint32_t w, h, fmt, pitch;
    uint32_t sw; /* MTLTextureSwizzleChannels, 0 for none */
    uint32_t len;
    /* Mip levels, 0 for one. The others follow the `len` bytes, each mg_level_bytes() long, without gaps between rows. */
    uint32_t levels;
};
static inline uint32_t mg_level_bytes(uint32_t w, uint32_t h, uint32_t bytes_per_pixel, uint32_t level) {
    return (w >> level ? w >> level : 1u) * (h >> level ? h >> level : 1u) * bytes_per_pixel;
}

/* A video picture: MTLPixelFormat 500 and its kin, which Apple's texture unit reads as RGB. For draws it is a texture like
 * one of MG_TEX. Luma and chroma are in the memory of the IOSurface, where the client has written back its caches, or with
 * `surface` 0 they follow, each pitch * rows bytes. */
struct mg_ycbcr {
    uint64_t id;
    uint32_t w, h, luma_pitch, chroma_pitch;
    uint32_t across, down; /* pixels a chroma sample covers */
    uint32_t ten;          /* 10 bits in the high end of 16 instead of 8 */
    uint32_t surface, pid; /* as in mg_surface; it needs MG_CAP_SURFACE */
    uint32_t luma_offset, chroma_offset;
    float red[4], green[4], blue[4]; /* of Y', Cb, Cr as they are stored and 1: from 0 to 1 */
    uint32_t pad;
};

struct mg_copy {
    uint64_t src, dst; /* the daemon has both, in the same format */
    uint32_t sx, sy, dx, dy, w, h;
};

/* MTLSamplerDescriptor's properties */
struct mg_sampler {
    uint8_t set; /* 0: none bound, the daemon takes a linear one */
    uint8_t min_filter, mag_filter, mip_filter;
    uint8_t address[3]; /* s, t, r */
    uint8_t normalized;
    float lod_min, lod_max;
};

struct mg_samplers {
    struct mg_sampler fragment[16];
};

/* Answered with `status` 1 when the daemon does not know the pipeline. The client can then describe it with MG_PIPELINE, eight
 * strings that each end with a zero: the label; for the vertex and then the fragment function the name, the name of the
 * function it is made from, and the description of its MTLFunctionConstantValues; and malum_dump_pso()'s text. The functions
 * are QuartzCore's, or SkyLight's if their names begin with MG_SKYLIGHT. */
#define MG_SKYLIGHT "SkyLight:"
struct mg_needs {
    char label[160];
    uint32_t fmt, pad; /* of the target */
};

struct mg_draw {
    char label[160];
    uint32_t prim, start, count, indexed, itype, inst;
    int32_t base_vertex;
    uint32_t has_vp, has_sc;
    float vp[6];
    uint32_t sc[4];
    uint32_t vb_len[16], fb_len[16]; /* bytes of each bound buffer, from its bound offset; 0: nothing bound */
    uint32_t ft_kind[32]; /* 0 none, 1 a render target the daemon has, 2 a texture sent with MG_TEX */
    uint64_t ft_id[32];
    uint64_t rt_id; /* the render target the draw is for */
    uint32_t ib_len;
    uint32_t rt_level;
};

struct mg_present {
    uint64_t id;
    uint32_t w, h;         /* of the target */
    uint32_t x, y, dw, dh; /* rectangle wanted; dw == 0: all of it */
};

struct mg_reply {
    uint32_t status;     /* 0 ok */
    uint32_t x, y, w, h; /* what was written to MG_FB */
    uint32_t draws, drawn, refused;
};

/* What older peers and recordings have */
_Static_assert(sizeof(struct mg_pass) == 56 && sizeof(struct mg_draw) == 768, "message layout");
_Static_assert(sizeof(struct mg_ycbcr) == 104, "message layout");

#endif
