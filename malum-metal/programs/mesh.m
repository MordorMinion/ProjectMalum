/*
 * Mesh draws: the buffer between object function, mesh function and draw (mesh.h).
 *
 * SPDX-License-Identifier: MIT
 */
#import "mesh.h"

/* The words of its head and of an entry of its table: nir_air.h in the library, which also says what they are */
enum { GRID, GRIDS = 3, PAYLOAD, PAYLOAD_WORDS, TABLE, OUT, HEAD_WORDS = 16, TABLE_WORDS = 8 };

/* What one part may take, unless a single threadgroup takes more, and what one dispatch may have */
enum { PART_WORDS = (16 << 20) / 4, PART_GROUPS = 65535 };

/* Threadgroups of a grid. None if a side of it is absurd (a shader or the GPU's buffer may have written it). */
static uint64_t grid_count(const uint32_t grid[3]) {
    if (grid[0] >> 20 != 0 || grid[1] >> 20 != 0 || grid[2] >> 20 != 0) {
        return 0;
    }
    return (uint64_t)grid[0] * grid[1] * grid[2];
}

id malum_mesh_objects(const struct malum_mesh_draw *draw) {
    const uint64_t count = grid_count(draw->grid), grids = (3 * count + 3) & ~3ull;
    const uint64_t words = HEAD_WORDS + grids + count * draw->object.payload_words;

    if (count == 0 || words * 4 > [draw->device maxBufferLength]) {
        return nil;
    }
    id<MTLBuffer> buffer = [[draw->device newBufferWithLength:words * 4
                                                      options:MTLResourceStorageModeShared] autorelease];
    uint32_t *head = [buffer contents];

    if (head == NULL) {
        return nil;
    }
    /* an object function that asks for no mesh threadgroups gets none */
    memset(head, 0, (HEAD_WORDS + grids) * 4);
    memcpy(head + GRID, draw->grid, sizeof(draw->grid));
    head[GRIDS] = HEAD_WORDS;
    head[PAYLOAD] = (uint32_t)(HEAD_WORDS + grids);
    head[PAYLOAD_WORDS] = draw->object.payload_words;
    return buffer;
}

/* The grid that threadgroup `at` of the object function asked for, or the draw's own; empty if it is more than allowed */
static void mesh_grid(const struct malum_mesh_draw *draw, uint64_t at, uint32_t grid[3]) {
    if (draw->object.stage == 0) {
        memcpy(grid, draw->grid, sizeof(draw->grid));
        return;
    }
    const uint32_t *head = [draw->objects contents];

    memcpy(grid, head + head[GRIDS] + 3 * at, 3 * 4);
    if (grid_count(grid) > MALUM_MESH_GRID_MAX) {
        memset(grid, 0, 3 * 4);
    }
}

id malum_mesh_next(struct malum_mesh_draw *draw, unsigned *threadgroups) {
    const uint64_t all = draw->object.stage != 0 ? grid_count(draw->grid) : 1;
    const unsigned most = MAX(1, MIN(PART_GROUPS, PART_WORDS / (draw->mesh.words + TABLE_WORDS)));
    const unsigned payload = draw->object.stage != 0 ? draw->object.payload_words : 0;
    uint32_t grid[3];
    unsigned count = 0;
    uint64_t first = draw->at, last = first;

    /* how many there are, and of which object threadgroups */
    for (uint64_t at = first, within = draw->within; at < all && count < most; at++, within = 0) {
        mesh_grid(draw, at, grid);
        const uint64_t left = grid_count(grid) - within;

        if (left == 0) {
            first += count == 0; /* nothing asked for before the first that did */
            continue;
        }
        last = at;
        count += (unsigned)MIN(left, most - count);
    }
    if (count == 0) {
        return nil;
    }
    const uint64_t payloads = (last - first + 1) * payload, table = HEAD_WORDS + payloads;
    const uint64_t out = table + (uint64_t)count * TABLE_WORDS,
                   words = out + (uint64_t)count * draw->mesh.words;
    id<MTLBuffer> buffer = [[draw->device newBufferWithLength:words * 4
                                                      options:MTLResourceStorageModeShared] autorelease];
    uint32_t *head = [buffer contents], *entry = head + table;

    if (head == NULL) {
        return nil;
    }
    memset(head, 0, HEAD_WORDS * 4);
    head[PAYLOAD] = HEAD_WORDS;
    head[PAYLOAD_WORDS] = payload;
    head[TABLE] = (uint32_t)table;
    head[OUT] = (uint32_t)out;
    if (payloads != 0) {
        const uint32_t *objects = [draw->objects contents];

        memcpy(head + HEAD_WORDS, objects + objects[PAYLOAD] + first * payload, payloads * 4);
    }
    if (draw->at != first) {
        draw->at = first;
        draw->within = 0;
    }
    for (unsigned n = 0; n < count;) {
        mesh_grid(draw, draw->at, grid);
        const uint64_t size = grid_count(grid);

        for (; draw->within < size && n < count; draw->within++, n++, entry += TABLE_WORDS) {
            const uint64_t w = draw->within;
            const uint32_t values[TABLE_WORDS] = {(uint32_t)(draw->at - first),
                                                  (uint32_t)(w % grid[0]),
                                                  (uint32_t)(w / grid[0] % grid[1]),
                                                  (uint32_t)(w / grid[0] / grid[1]),
                                                  grid[0],
                                                  grid[1],
                                                  grid[2]};

            memcpy(entry, values, sizeof(values));
        }
        if (draw->within == size) {
            draw->at++;
            draw->within = 0;
        }
    }
    *threadgroups = count;
    return buffer;
}
