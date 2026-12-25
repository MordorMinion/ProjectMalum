/*
 * The tree of boxes in an acceleration structure (accel_tree.h).
 *
 * SPDX-License-Identifier: MIT
 *
 * Boxes are divided where the surface area heuristic says that a ray has the least to look at, among BINS places on each axis
 * (Wald, "On fast Construction of SAH-based Bounding Volume Hierarchies", 2007).
 */
#include "accel_tree.h"
#include <float.h>
#include <math.h>
#include <string.h>

enum { BINS = 12, TASKS = 64 };

struct task {
    uint32_t first, count, depth;
    uint32_t *child; /* where its number goes */
};

static const struct accel_box empty = {{FLT_MAX, FLT_MAX, FLT_MAX}, {-FLT_MAX, -FLT_MAX, -FLT_MAX}};

static void grow(struct accel_box *box, const struct accel_box *by) {
    for (unsigned k = 0; k < 3; k++) {
        box->low[k] = fminf(box->low[k], by->low[k]);
        box->high[k] = fmaxf(box->high[k], by->high[k]);
    }
}

static float area(const struct accel_box *box) {
    const float x = box->high[0] - box->low[0], y = box->high[1] - box->low[1],
                z = box->high[2] - box->low[2];

    return x < 0 ? 0 : x * y + y * z + z * x;
}

/* Twice the middle of a box on an axis */
static float middle(const struct accel_box *box, unsigned axis) {
    return box->low[axis] + box->high[axis];
}

static unsigned bin_of(float at, float from, float scale) {
    const int bin = (int)((at - from) * scale);

    return bin < 0 ? 0 : bin >= BINS ? BINS - 1 : (unsigned)bin;
}

/* Puts the boxes of a task in two groups and says how many are in the first; half of them if no place is better than another
 * or the tree would get too deep otherwise */
static uint32_t divide(const struct accel_box *box, const struct task *t, uint32_t *order) {
    struct accel_box middles = empty;
    float best = FLT_MAX, best_scale = 0;
    unsigned best_axis = 0, best_bin = 0, levels = 0;

    while (t->count >> levels > 1) {
        levels++;
    }
    if (t->depth + levels + 2 >= ACCEL_DEPTH) {
        return t->count / 2;
    }
    for (uint32_t i = 0; i < t->count; i++) {
        const struct accel_box *one = &box[order[t->first + i]];
        struct accel_box point;

        for (unsigned k = 0; k < 3; k++) {
            point.low[k] = point.high[k] = middle(one, k);
        }
        grow(&middles, &point);
    }
    for (unsigned axis = 0; axis < 3; axis++) {
        const float size = middles.high[axis] - middles.low[axis], scale = BINS / size;
        struct accel_box bin[BINS], after[BINS];
        uint32_t in_bin[BINS] = {0}, count = 0;

        if (!(size > 0) || !isfinite(scale)) {
            continue;
        }
        for (unsigned k = 0; k < BINS; k++) {
            bin[k] = empty;
        }
        for (uint32_t i = 0; i < t->count; i++) {
            const struct accel_box *one = &box[order[t->first + i]];
            const unsigned k = bin_of(middle(one, axis), middles.low[axis], scale);

            grow(&bin[k], one);
            in_bin[k]++;
        }
        after[BINS - 1] = bin[BINS - 1];
        for (unsigned k = BINS - 1; k > 0; k--) {
            after[k - 1] = bin[k - 1];
            grow(&after[k - 1], &after[k]);
        }
        struct accel_box before = empty;

        for (unsigned k = 0; k + 1 < BINS; k++) {
            grow(&before, &bin[k]);
            count += in_bin[k];
            const float cost = area(&before) * (float)count + area(&after[k + 1]) * (float)(t->count - count);

            if (count != 0 && count != t->count && cost < best) {
                best = cost;
                best_axis = axis;
                best_bin = k;
                best_scale = scale;
            }
        }
    }
    if (best == FLT_MAX) {
        return t->count / 2;
    }
    uint32_t low = t->first, high = t->first + t->count;

    while (low < high) {
        const uint32_t one = order[low];

        if (bin_of(middle(&box[one], best_axis), middles.low[best_axis], best_scale) <= best_bin) {
            low++;
        } else {
            order[low] = order[--high];
            order[high] = one;
        }
    }
    return low - t->first;
}

uint32_t accel_tree(const struct accel_box *box, uint32_t count, unsigned leaf, uint32_t *node,
                    uint32_t *order, uint32_t *root) {
    struct task task[TASKS];
    unsigned tasks = 0;
    uint32_t nodes = 0;

    *root = ACCEL_NOTHING;
    for (uint32_t i = 0; i < count; i++) {
        order[i] = i;
    }
    if (count != 0) {
        task[tasks++] = (struct task){0, count, 0, root};
    }
    while (tasks != 0) {
        const struct task t = task[--tasks];

        if (t.count <= leaf) {
            *t.child = ACCEL_LEAF | (t.count - 1) << ACCEL_LEAF_COUNT_SHIFT | t.first;
            continue;
        }
        const uint32_t half = divide(box, &t, order);
        const struct task part[2] = {
            {t.first, half, t.depth + 1, &node[nodes * ACCEL_NODE_WORDS + 3]},
            {t.first + half, t.count - half, t.depth + 1, &node[nodes * ACCEL_NODE_WORDS + 11]},
        };

        *t.child = nodes;
        for (unsigned side = 0; side < 2; side++) {
            struct accel_box around = empty;
            float *at = (float *)&node[nodes * ACCEL_NODE_WORDS + 8 * side];

            for (uint32_t i = 0; i < part[side].count; i++) {
                grow(&around, &box[order[part[side].first + i]]);
            }
            memcpy(at, around.low, sizeof(around.low));
            memcpy(at + 4, around.high, sizeof(around.high));
            node[nodes * ACCEL_NODE_WORDS + 8 * side + 7] = 0;
            task[tasks++] = part[side];
        }
        nodes++;
    }
    return nodes;
}

int accel_invert(const float from[12], float to[12]) {
    const double a = from[0], b = from[1], c = from[2], d = from[4], e = from[5], f = from[6], g = from[8],
                 h = from[9], i = from[10];
    const double determinant = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    const double part[9] = {e * i - f * h, c * h - b * i, b * f - c * e, f * g - d * i, a * i - c * g,
                            c * d - a * f, d * h - e * g, b * g - a * h, a * e - b * d};

    if (determinant == 0 || !isfinite(determinant)) {
        return 0;
    }
    for (unsigned row = 0; row < 3; row++) {
        double moved = 0;

        for (unsigned k = 0; k < 3; k++) {
            const double value = part[row * 3 + k] / determinant;

            to[row * 4 + k] = (float)value;
            moved -= value * from[k * 4 + 3];
        }
        to[row * 4 + 3] = (float)moved;
    }
    return 1;
}
