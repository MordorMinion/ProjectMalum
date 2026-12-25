/* Heaps and fences for MalumMaliMetal (heap.m).
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#import <Metal/Metal.h>

/* nil for a heap of no size and for one of sparse textures */
id malum_heap_new(id device, MTLHeapDescriptor *descriptor);
id malum_fence_new(id device);
MTLSizeAndAlign malum_heap_buffer_size(NSUInteger length);
MTLSizeAndAlign malum_heap_texture_size(NSUInteger bytes);

/* What a resource answers about its heap; nil, 0 and NO if it has none */
id malum_heap_of(id resource);
NSUInteger malum_heap_offset(id resource);
BOOL malum_heap_aliasable(id resource);
void malum_heap_make_aliasable(id resource);
