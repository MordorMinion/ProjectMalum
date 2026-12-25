/* Trees over boxes of several kinds (accel_tree.c), and inverted transforms: prints one line for each, OK or what is wrong. */
#include "accel_tree.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

struct check {
    const struct accel_box *box;
    const uint32_t *node, *order;
    uint32_t count, seen;
    unsigned deepest, leaf;
    const char *wrong;
};

static float rnd(void) {
    return (float)rand() / (float)RAND_MAX;
}

static int in(const struct accel_box *one, const struct accel_box *other) {
    for (int k = 0; k < 3; k++) {
        if (one->low[k] < other->low[k] || one->high[k] > other->high[k]) {
            return 0;
        }
    }
    return 1;
}

static void walk(struct check *c, uint32_t child, unsigned depth, const struct accel_box *around) {
    if (depth > c->deepest) {
        c->deepest = depth;
    }
    if (child & ACCEL_LEAF) {
        const uint32_t n = (child >> ACCEL_LEAF_COUNT_SHIFT & 7) + 1, first = child & 0x0fffffff;

        if (n > c->leaf || first + n > c->count) {
            c->wrong = "a leaf of too many";
            return;
        }
        for (uint32_t i = 0; i < n; i++, c->seen++) {
            if (around != NULL && !in(&c->box[c->order[first + i]], around)) {
                c->wrong = "a box outside of its leaf's";
            }
        }
        return;
    }
    for (int side = 0; side < 2; side++) {
        const float *at = (const float *)&c->node[child * ACCEL_NODE_WORDS + 8 * side];
        const struct accel_box box = {{at[0], at[1], at[2]}, {at[4], at[5], at[6]}};

        if (around != NULL && !in(&box, around)) {
            c->wrong = "a node outside of the one above";
        }
        walk(c, c->node[child * ACCEL_NODE_WORDS + 8 * side + 3], depth + 1, &box);
    }
}

/* 0 all over, 1 points, 2 crowded towards one end, 3 a line, 4 all in one place */
static const char *tree(int kind, uint32_t count, unsigned leaf) {
    struct accel_box *box = malloc(count * sizeof(*box));
    uint32_t *node = malloc(count * ACCEL_NODE_WORDS * sizeof(*node)),
             *order = malloc(count * sizeof(*order)), root;
    char *once = calloc(count, 1);
    const float size = kind == 1 ? 0 : 0.01f;

    for (uint32_t i = 0; i < count; i++) {
        const float p[3] = {kind == 2   ? powf(2, -(float)(i % 120))
                            : kind == 4 ? 1
                                        : rnd(),
                            kind >= 3 ? 0 : rnd(), kind >= 3 ? 0 : rnd()};

        for (int k = 0; k < 3; k++) {
            box[i].low[k] = p[k];
            box[i].high[k] = p[k] + size * rnd();
        }
    }
    struct check c = {.box = box, .node = node, .order = order, .count = count, .leaf = leaf};

    if (accel_tree(box, count, leaf, node, order, &root) >= count && count > 1) {
        c.wrong = "as many nodes as boxes";
    }
    for (uint32_t i = 0; i < count; i++) {
        if (order[i] >= count || once[order[i]]++) {
            c.wrong = "a box twice";
        }
    }
    if (c.wrong == NULL) {
        walk(&c, root, 0, NULL);
    }
    if (c.wrong == NULL && (c.seen != count || c.deepest > ACCEL_DEPTH)) {
        c.wrong = "boxes left out, or a tree too deep";
    }
    free(box);
    free(node);
    free(order);
    free(once);
    return c.wrong;
}

static const char *inverse(void) {
    float from[12], to[12], flat[12] = {1, 2, 3, 4, 2, 4, 6, 8, 0, 0, 1, 0};

    for (int n = 0; n < 1000; n++) {
        const float p[3] = {rnd(), rnd(), rnd()};
        float q[3], back, largest = 1;

        for (int k = 0; k < 12; k++) {
            from[k] = rnd() * 4 - 2;
        }
        if (!accel_invert(from, to)) {
            continue;
        }
        for (int k = 0; k < 12; k++) {
            largest = fmaxf(largest, fabsf(to[k]));
        }
        for (int k = 0; k < 3; k++) {
            q[k] = from[4 * k] * p[0] + from[4 * k + 1] * p[1] + from[4 * k + 2] * p[2] + from[4 * k + 3];
        }
        for (int k = 0; k < 3; k++) {
            back = to[4 * k] * q[0] + to[4 * k + 1] * q[1] + to[4 * k + 2] * q[2] + to[4 * k + 3];
            if (fabsf(back - p[k]) > 1e-5f * largest) {
                return "a point does not come back";
            }
        }
    }
    return accel_invert(flat, to) ? "a flat transform has an inverse" : NULL;
}

int main(void) {
    uint32_t root = 0;

    for (int kind = 0; kind < 5; kind++) {
        for (uint32_t count = 1; count < 30000; count = count < 10 ? count + 1 : count * 5) {
            for (unsigned leaf = 1; leaf <= 4; leaf += 3) {
                const char *wrong = tree(kind, count, leaf);

                if (wrong != NULL) {
                    printf("kind %d, %u boxes, %u in a leaf: %s\n", kind, count, leaf, wrong);
                    return 1;
                }
            }
        }
        printf("kind %d OK\n", kind);
    }
    if (accel_tree(NULL, 0, 4, NULL, NULL, &root) != 0 || root != ACCEL_NOTHING) {
        printf("nothing: not a tree of nothing\n");
        return 1;
    }
    const char *wrong = inverse();

    printf("inverse %s\n", wrong ? wrong : "OK");
    return wrong != NULL;
}
