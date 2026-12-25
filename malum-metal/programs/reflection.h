/* Metal's reflection of a pipeline (reflection.m).
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#import <Metal/Metal.h>

#include "air_metal.h"

/* An MTLRenderPipelineReflection and an MTLComputePipelineReflection, autoreleased. `streams`: the buffers, a bit each, that
 * the vertex descriptor reads out of. `told` is for OpenGL (opengl.h). */
id malum_render_reflection(const struct rwa_argument *vertex, unsigned vertices, unsigned streams,
                           MTLVertexDescriptor *descriptor, const struct rwa_argument *fragment,
                           unsigned fragments, NSData *vertex_told, NSData *fragment_told);
id malum_compute_reflection(const struct rwa_argument *argument, unsigned count, NSData *told);
