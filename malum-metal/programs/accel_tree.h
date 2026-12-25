/* The tree of boxes in an acceleration structure (accel_tree.c), and the words of the structure.
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* As the shaders read it: nir_air.h in the library (RAY_), which says what each is */
enum {
    ACCEL_ADDRESS,
    ACCEL_KIND = 2,
    ACCEL_ROOT,
    ACCEL_NODES,
    ACCEL_PRIMITIVES,
    ACCEL_COUNT,
    ACCEL_BYTES, /* that are in use, for this driver alone, like the next: the box around everything, low and high */
    ACCEL_BOX,
    ACCEL_HEAD_WORDS = 16,
    ACCEL_NODE_WORDS = 16,
    ACCEL_PRIMITIVE_WORDS = 12,
    ACCEL_INSTANCE_WORDS = 32,
};
enum { ACCEL_OBJECT = 1, ACCEL_SCENE = 2 };
enum { ACCEL_TO_OBJECT, ACCEL_TO_WORLD = 12, ACCEL_OF = 24, ACCEL_MASK = 26, ACCEL_OPTIONS, ACCEL_IDS };
#define ACCEL_NOTHING 0xffffffffu
#define ACCEL_LEAF 0x80000000u
#define ACCEL_LEAF_COUNT_SHIFT 28
#define ACCEL_MOST_PRIMITIVES (1u << 24) /* places are 32 bits wide */
#define ACCEL_OPAQUE 0x80000000u
#define ACCEL_IS_BOX 0x40000000u

/* The most nodes one after another from the root to a leaf: two such trees fill the shaders' stack */
enum { ACCEL_DEPTH = 31 };

struct accel_box {
    float low[3], high[3];
};

/*
 * A tree over `count` boxes with at most `leaf` (up to 8) in a leaf. `node` has room for `count` nodes, `order` gets which box
 * is at which place, and `*root` where the shaders begin. Returns the number of nodes.
 */
uint32_t accel_tree(const struct accel_box *box, uint32_t count, unsigned leaf, uint32_t *node,
                    uint32_t *order, uint32_t *root);

/* The inverse of a transform of three rows with four values each, 0 if it has none */
int accel_invert(const float from[12], float to[12]);
