/* Acceleration structures for MalumMaliMetal (accel.m), which are buffers with a tree in them.
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#import <Metal/Metal.h>

/* What a structure for this descriptor needs; no size if there is something in it that this driver cannot do */
MTLAccelerationStructureSizes malum_accel_sizes(MTLAccelerationStructureDescriptor *descriptor,
                                                const char **why);
/* The buffers that a build reads */
NSArray *malum_accel_sources(MTLAccelerationStructureDescriptor *descriptor);

/* A new structure in the `length` bytes at `memory`, which the GPU sees at `address`: nothing in it yet */
void malum_accel_begin(void *memory, NSUInteger length, uint64_t address);
void malum_accel_end(uint64_t address);
/* Builds. The GPU is done with the memory and with everything that is read. */
BOOL malum_accel_build(void *memory, NSUInteger length, MTLAccelerationStructureDescriptor *descriptor,
                       const char **why);
/* The bytes that a structure uses, and a copy of it */
NSUInteger malum_accel_used(const void *memory);
BOOL malum_accel_copy(const void *from, void *to, NSUInteger length);
