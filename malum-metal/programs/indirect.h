/* Indirect command buffers for MalumMaliMetal (indirect.m).
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#import <Metal/Metal.h>

/*
 * The commands as 32-bit words, written by the processor or by a shader (air_intrinsics.c in the library writes the same):
 * a head, then `stride` words for each command, of which the first are ICB_WORDS and the rest two for each place for a
 * buffer, those of the vertex stage or a kernel first.
 */
enum { ICB_EPOCH, ICB_STRIDE, ICB_FRAGMENT, ICB_COUNT, ICB_HEAD = 16 };
enum {
    ICB_KIND,
    ICB_PIPELINE,
    ICB_TABLE,
    ICB_BARRIER,
    ICB_ARGS,
    ICB_STATE = 12,
    ICB_BIAS,
    ICB_DEPTH = 16,
    ICB_WORDS = 24
};
/* Of what ICB_STATE tells that the command has set it; the low bits of each byte are the value */
enum {
    ICB_CULL = 1 << 7,
    ICB_WINDING = 1 << 15,
    ICB_FILL = 1 << 23,
    ICB_CLIP = 1 << 31,
};
/* What a command is, and its arguments from ICB_ARGS on */
enum {
    ICB_NOTHING,
    ICB_DRAW,         /* primitive, start, count, instances, first instance */
    ICB_DRAW_INDEXED, /* primitive, count, type of an index, instances, first vertex, first instance, place, offset */
    ICB_GROUPS,  /* threadgroups in x, y and z, threads of a group in x, y and z */
    ICB_THREADS, /* threads in x, y and z, threads of a group in x, y and z */
};

struct malum_icb_buffer {
    id buffer; /* nil: none was set */
    NSUInteger offset;
};
struct malum_icb_command {
    unsigned kind;
    const int32_t *args;
    id pipeline; /* nil: the encoder's */
    struct malum_icb_buffer index;
    uint32_t state;              /* ICB_CULL and so on: those that are the command's own */
    const float *bias;           /* depth bias, slope scale, clamp; NULL: the encoder's */
    id depth;                    /* nil: the encoder's */
    const uint32_t *threadgroup; /* `threadgroups` lengths of threadgroup memory */
    unsigned threadgroups;
};

id malum_icb_new(id device, MTLIndirectCommandBufferDescriptor *descriptor, NSUInteger count);
BOOL malum_icb_is(id object);
BOOL malum_icb_inherits_buffers(id icb);
/* Command `at` as it is now, NO if there is none. The GPU has to be done with the buffer (malum_icb_backing). */
BOOL malum_icb_read(id icb, NSUInteger at, struct malum_icb_command *command);
/* What it sets at place `slot` of the vertex stage or the kernel, or of the fragment stage */
struct malum_icb_buffer malum_icb_buffer_at(id icb, NSUInteger at, BOOL fragment, NSUInteger slot);
NSUInteger malum_icb_slots(id icb, BOOL fragment);
void malum_icb_reset(id icb, NSRange range);
void malum_icb_copy(id from, NSRange range, id to, NSUInteger at);

/* The commands as a buffer for a shader, nil as long as no shader has been given them */
id malum_icb_backing(id icb);
id malum_icb_make_backing(id icb);
/* The indirect command buffer whose commands are in this buffer, nil if it is an ordinary one */
id malum_icb_of_backing(id buffer);
/* Before a dispatch whose shader may write commands: what the numbers of its buffers stand for */
void malum_icb_will_be_written(id icb, id const *buffers, const size_t *offsets, unsigned count);

/* A number for a pipeline that a shader can write into a command, as long as the pipeline lives */
uint32_t malum_pipeline_number(id pipeline);
void malum_pipeline_gone(id pipeline);
