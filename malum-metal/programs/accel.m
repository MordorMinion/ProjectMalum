/*
 * Acceleration structures (accel.h): what Metal's descriptors say, as the words the shaders read (accel_tree.h).
 *
 * SPDX-License-Identifier: MIT
 */
#import "accel.h"
#include "accel_tree.h"
#include <math.h>
#include <os/lock.h>

/* Where each structure of this program is, by its address on the GPU: a scene names its objects by them */
static NSMutableDictionary<NSNumber *, NSValue *> *structures;
static os_unfair_lock structures_lock = OS_UNFAIR_LOCK_INIT;

static const uint32_t *structure_at(uint64_t address) {
    os_unfair_lock_lock(&structures_lock);
    const uint32_t *head = [structures[@(address)] pointerValue];
    os_unfair_lock_unlock(&structures_lock);
    return head;
}

void malum_accel_begin(void *memory, NSUInteger length, uint64_t address) {
    uint32_t *head = memory;

    memset(head, 0, ACCEL_HEAD_WORDS * 4);
    memcpy(head + ACCEL_ADDRESS, &address, sizeof(address));
    head[ACCEL_KIND] = ACCEL_OBJECT;
    head[ACCEL_ROOT] = ACCEL_NOTHING;
    head[ACCEL_BYTES] = ACCEL_HEAD_WORDS * 4;
    os_unfair_lock_lock(&structures_lock);
    if (structures == nil) {
        structures = [NSMutableDictionary new];
    }
    structures[@(address)] = [NSValue valueWithPointer:memory];
    os_unfair_lock_unlock(&structures_lock);
}

void malum_accel_end(uint64_t address) {
    os_unfair_lock_lock(&structures_lock);
    [structures removeObjectForKey:@(address)];
    os_unfair_lock_unlock(&structures_lock);
}

/* -- what is in a descriptor --------------------------------------------------------------------------------------------- */

static NSUInteger geometry_count(MTLAccelerationStructureGeometryDescriptor *geometry, const char **why) {
    if ([geometry isKindOfClass:[MTLAccelerationStructureTriangleGeometryDescriptor class]]) {
        return ((MTLAccelerationStructureTriangleGeometryDescriptor *)geometry).triangleCount;
    }
    if ([geometry isKindOfClass:[MTLAccelerationStructureBoundingBoxGeometryDescriptor class]]) {
        return ((MTLAccelerationStructureBoundingBoxGeometryDescriptor *)geometry).boundingBoxCount;
    }
    *why = "curves and geometry in motion are not implemented";
    return NSNotFound;
}

/* How many primitives there are, NSNotFound if there is one of a kind this driver does not have */
static NSUInteger primitive_count(MTLAccelerationStructureDescriptor *descriptor, const char **why) {
    NSUInteger count = 0;

    if ([descriptor isKindOfClass:[MTLPrimitiveAccelerationStructureDescriptor class]]) {
        for (MTLAccelerationStructureGeometryDescriptor *one in (
                 (MTLPrimitiveAccelerationStructureDescriptor *)descriptor)
                 .geometryDescriptors) {
            const NSUInteger n = geometry_count(one, why);

            if (n == NSNotFound) {
                return n;
            }
            count += n;
        }
    } else if ([descriptor isKindOfClass:[MTLInstanceAccelerationStructureDescriptor class]]) {
        MTLInstanceAccelerationStructureDescriptor *scene = (id)descriptor;

        if (scene.instanceDescriptorType != MTLAccelerationStructureInstanceDescriptorTypeDefault &&
            scene.instanceDescriptorType != MTLAccelerationStructureInstanceDescriptorTypeUserID &&
            scene.instanceDescriptorType != MTLAccelerationStructureInstanceDescriptorTypeIndirect) {
            *why = "instances in motion are not implemented";
            return NSNotFound;
        }
        count = scene.instanceCount;
    } else if ([descriptor isKindOfClass:[MTLIndirectInstanceAccelerationStructureDescriptor class]]) {
        MTLIndirectInstanceAccelerationStructureDescriptor *scene = (id)descriptor;

        if (scene.instanceDescriptorType == MTLAccelerationStructureInstanceDescriptorTypeIndirectMotion) {
            *why = "instances in motion are not implemented";
            return NSNotFound;
        }
        count = scene.maxInstanceCount;
    } else {
        *why = "a descriptor of an unknown kind";
        return NSNotFound;
    }
    if (count > ACCEL_MOST_PRIMITIVES) {
        *why = "more primitives than a structure can have here";
        return NSNotFound;
    }
    return count;
}

static BOOL is_scene(MTLAccelerationStructureDescriptor *descriptor) {
    return ![descriptor isKindOfClass:[MTLPrimitiveAccelerationStructureDescriptor class]];
}

/* Bytes for so many primitives with a node for each, which is more than a tree over them has */
static NSUInteger structure_bytes(NSUInteger count, BOOL scene) {
    return 4 * (ACCEL_HEAD_WORDS +
                count * (ACCEL_NODE_WORDS + (scene ? ACCEL_INSTANCE_WORDS : ACCEL_PRIMITIVE_WORDS)));
}

MTLAccelerationStructureSizes malum_accel_sizes(MTLAccelerationStructureDescriptor *descriptor,
                                                const char **why) {
    const NSUInteger count = primitive_count(descriptor, why);

    if (count == NSNotFound) {
        return (MTLAccelerationStructureSizes){0, 0, 0};
    }
    /* the scratch buffers are not used, but a program makes them, and one of no size is an error */
    return (MTLAccelerationStructureSizes){structure_bytes(count, is_scene(descriptor)), 256, 256};
}

NSArray *malum_accel_sources(MTLAccelerationStructureDescriptor *descriptor) {
    NSMutableArray *all = [NSMutableArray array];
#define ADD(buffer)                                                                                          \
    do {                                                                                                     \
        id one_ = (buffer);                                                                                  \
        if (one_ != nil) [all addObject:one_];                                                               \
    } while (0)
    if ([descriptor isKindOfClass:[MTLPrimitiveAccelerationStructureDescriptor class]]) {
        for (id one in ((MTLPrimitiveAccelerationStructureDescriptor *)descriptor).geometryDescriptors) {
            if ([one isKindOfClass:[MTLAccelerationStructureTriangleGeometryDescriptor class]]) {
                MTLAccelerationStructureTriangleGeometryDescriptor *triangles = one;

                ADD(triangles.vertexBuffer);
                ADD(triangles.indexBuffer);
                ADD(triangles.transformationMatrixBuffer);
            } else if ([one isKindOfClass:[MTLAccelerationStructureBoundingBoxGeometryDescriptor class]]) {
                ADD(((MTLAccelerationStructureBoundingBoxGeometryDescriptor *)one).boundingBoxBuffer);
            }
        }
    } else {
        ADD([(MTLInstanceAccelerationStructureDescriptor *)descriptor instanceDescriptorBuffer]);
        if ([descriptor isKindOfClass:[MTLIndirectInstanceAccelerationStructureDescriptor class]]) {
            ADD([(MTLIndirectInstanceAccelerationStructureDescriptor *)descriptor instanceCountBuffer]);
        }
    }
#undef ADD
    return all;
}

/* -- reading what the program has written ------------------------------------------------------------------------------- */

/* The bytes of `buffer` from `offset` on, NULL if there are not `size` of them */
static const uint8_t *bytes_of(id<MTLBuffer> buffer, NSUInteger offset, NSUInteger size) {
    const uint8_t *all = [buffer contents];

    return all != NULL && offset <= [buffer length] && size <= [buffer length] - offset ? all + offset : NULL;
}
static NSUInteger span(NSUInteger count, NSUInteger stride, NSUInteger last) {
    return count != 0 ? (count - 1) * stride + last : 0;
}

/* A position in one of Metal's formats for them */
enum part { FLOAT, HALF, SHORT, USHORT, CHAR, UCHAR };
static BOOL position_format(MTLAttributeFormat format, enum part *part, unsigned *parts) {
    static const struct {
        MTLAttributeFormat first; /* the one with two parts */
        enum part part;
    } kinds[] = {
        {MTLAttributeFormatFloat2, FLOAT},           {MTLAttributeFormatHalf2, HALF},
        {MTLAttributeFormatShort2Normalized, SHORT}, {MTLAttributeFormatUShort2Normalized, USHORT},
        {MTLAttributeFormatChar2Normalized, CHAR},   {MTLAttributeFormatUChar2Normalized, UCHAR},
    };

    if (format == MTLAttributeFormatInvalid) {
        format = MTLAttributeFormatFloat3;
    }
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(*kinds); i++) {
        if (format >= kinds[i].first && format <= kinds[i].first + 2) {
            *part = kinds[i].part;
            *parts = 2 + (unsigned)(format - kinds[i].first);
            return YES;
        }
    }
    return NO;
}
static unsigned part_bytes(enum part part) {
    return part == FLOAT ? 4 : part >= CHAR ? 1 : 2;
}
static void read_position(const uint8_t *from, enum part part, unsigned parts, float to[3]) {
    to[2] = 0;
    for (unsigned k = 0; k < MIN(parts, 3); k++) {
        switch (part) {
        case FLOAT:
            memcpy(&to[k], from + 4 * k, 4);
            break;
        case HALF:
            to[k] = ((const __fp16 *)from)[k];
            break;
        case SHORT:
            to[k] = fmaxf(((const int16_t *)from)[k] / 32767.0f, -1);
            break;
        case USHORT:
            to[k] = ((const uint16_t *)from)[k] / 65535.0f;
            break;
        case CHAR:
            to[k] = fmaxf(((const int8_t *)from)[k] / 127.0f, -1);
            break;
        case UCHAR:
            to[k] = from[k] / 255.0f;
            break;
        }
    }
}

/* A transform of Metal's as three rows of four */
static void read_transform(const void *from, MTLMatrixLayout layout, float row[12]) {
    float value[12];

    memcpy(value, from, sizeof(value));
    for (unsigned i = 0; i < 12; i++) {
        row[i] = layout == MTLMatrixLayoutRowMajor ? value[i] : value[i % 4 * 3 + i / 4];
    }
}
static void move(const float row[12], float p[3]) {
    const float x = p[0], y = p[1], z = p[2];

    for (unsigned k = 0; k < 3; k++) {
        p[k] = row[4 * k] * x + row[4 * k + 1] * y + row[4 * k + 2] * z + row[4 * k + 3];
    }
}

/* -- building ------------------------------------------------------------------------------------------------------------ */

/* The primitives as they come, before the tree says in which order they are kept */
struct draft {
    uint32_t *words; /* `size` for each */
    unsigned size;
    struct accel_box *box;
    uint32_t count, room;
};

static BOOL is_somewhere(const struct accel_box *box) {
    for (unsigned k = 0; k < 3; k++) {
        if (!isfinite(box->low[k]) || !isfinite(box->high[k])) {
            return NO;
        }
    }
    return YES;
}
static void surround(struct accel_box *box, const float p[3], BOOL first) {
    for (unsigned k = 0; k < 3; k++) {
        box->low[k] = first || isnan(p[k]) ? p[k] : fminf(box->low[k], p[k]);
        box->high[k] = first || isnan(p[k]) ? p[k] : fmaxf(box->high[k], p[k]);
    }
}

/* The next primitive of a geometry: three points, or the two corners of a box. One with a point nowhere is left out. */
static void add_primitive(struct draft *draft, float point[3][3], uint32_t number, uint32_t geometry,
                          uint32_t function) {
    struct accel_box *box = &draft->box[draft->count];
    uint32_t *words = &draft->words[draft->count * draft->size];
    const uint32_t after[3] = {number, geometry, function};

    for (unsigned k = 0; k < (geometry & ACCEL_IS_BOX ? 2 : 3); k++) {
        surround(box, point[k], k == 0);
    }
    if (!is_somewhere(box)) {
        return;
    }
    for (unsigned k = 0; k < 3; k++) {
        memcpy(words + 4 * k, point[k], 3 * sizeof(float));
        words[4 * k + 3] = after[k];
    }
    draft->count++;
}

static BOOL add_triangles(struct draft *draft, MTLAccelerationStructureTriangleGeometryDescriptor *g,
                          uint32_t geometry, const char **why) {
    const NSUInteger count = g.triangleCount, index_size = g.indexType == MTLIndexTypeUInt32 ? 4 : 2;
    const uint32_t function = (uint32_t)g.intersectionFunctionTableOffset;
    enum part part;
    unsigned parts;

    if (!position_format(g.vertexFormat, &part, &parts)) {
        *why = "vertices of a format this driver does not read";
        return NO;
    }
    const NSUInteger size = part_bytes(part) * parts, stride = g.vertexStride != 0 ? g.vertexStride : size;
    const uint8_t *index =
        g.indexBuffer != nil ? bytes_of(g.indexBuffer, g.indexBufferOffset, 3 * count * index_size) : NULL;
    const uint8_t *vertex =
        bytes_of(g.vertexBuffer, g.vertexBufferOffset, index != NULL ? size : span(3 * count, stride, size));
    const void *transform =
        g.transformationMatrixBuffer != nil
            ? bytes_of(g.transformationMatrixBuffer, g.transformationMatrixBufferOffset, 48)
            : NULL;
    float row[12];

    if (vertex == NULL || (g.indexBuffer != nil && index == NULL) ||
        (g.transformationMatrixBuffer != nil && transform == NULL)) {
        *why = "triangles that end past their buffers";
        return NO;
    }
    const NSUInteger vertices = ([g.vertexBuffer length] - g.vertexBufferOffset - size) / stride + 1;

    if (transform != NULL) {
        read_transform(transform, g.transformationMatrixLayout, row);
    }
    for (NSUInteger i = 0; i < count; i++) {
        float point[3][3];
        BOOL there = YES;

        for (unsigned k = 0; k < 3; k++) {
            NSUInteger n = 3 * i + k;

            if (index != NULL) {
                n = index_size == 4 ? ((const uint32_t *)index)[n] : ((const uint16_t *)index)[n];
            }
            there = there && n < vertices;
            if (there) {
                read_position(vertex + n * stride, part, parts, point[k]);
                if (transform != NULL) {
                    move(row, point[k]);
                }
            }
        }
        if (there) {
            add_primitive(draft, point, (uint32_t)i, geometry, function);
        }
    }
    return YES;
}

static BOOL add_boxes(struct draft *draft, MTLAccelerationStructureBoundingBoxGeometryDescriptor *g,
                      uint32_t geometry, const char **why) {
    const NSUInteger count = g.boundingBoxCount, stride = g.boundingBoxStride != 0 ? g.boundingBoxStride : 24;
    const uint8_t *box = bytes_of(g.boundingBoxBuffer, g.boundingBoxBufferOffset, span(count, stride, 24));

    if (box == NULL) {
        *why = "boxes that end past their buffer";
        return NO;
    }
    for (NSUInteger i = 0; i < count; i++) {
        float point[3][3] = {{0}};

        memcpy(point, box + i * stride, 24);
        add_primitive(draft, point, (uint32_t)i, geometry | ACCEL_IS_BOX,
                      (uint32_t)g.intersectionFunctionTableOffset);
    }
    return YES;
}

static BOOL add_instances(struct draft *draft, MTLAccelerationStructureDescriptor *descriptor,
                          const char **why) {
    MTLInstanceAccelerationStructureDescriptor *scene =
        (id)descriptor; /* the two classes have these properties in common */
    const BOOL indirect =
        [descriptor isKindOfClass:[MTLIndirectInstanceAccelerationStructureDescriptor class]];
    const MTLAccelerationStructureInstanceDescriptorType type = scene.instanceDescriptorType;
    const BOOL by_address = type == MTLAccelerationStructureInstanceDescriptorTypeIndirect;
    const BOOL with_id = type == MTLAccelerationStructureInstanceDescriptorTypeUserID;
    const NSUInteger size = by_address ? sizeof(MTLIndirectAccelerationStructureInstanceDescriptor)
                            : with_id  ? sizeof(MTLAccelerationStructureUserIDInstanceDescriptor)
                                       : sizeof(MTLAccelerationStructureInstanceDescriptor);
    const NSUInteger stride = scene.instanceDescriptorStride != 0 ? scene.instanceDescriptorStride : size;
    NSArray *objects = indirect ? nil : scene.instancedAccelerationStructures;
    NSUInteger count = draft->room;

    if (indirect) {
        MTLIndirectInstanceAccelerationStructureDescriptor *more = (id)descriptor;
        const uint8_t *given = bytes_of(more.instanceCountBuffer, more.instanceCountBufferOffset, 4);

        if (given == NULL) {
            *why = "a scene without a count of its instances";
            return NO;
        }
        count = MIN(count, *(const uint32_t *)given);
    }
    const uint8_t *all = bytes_of(scene.instanceDescriptorBuffer, scene.instanceDescriptorBufferOffset,
                                  span(count, stride, size));

    if (all == NULL && count != 0) {
        *why = "instances that end past their buffer";
        return NO;
    }
    for (NSUInteger i = 0; i < count; i++) {
        uint32_t *words = &draft->words[draft->count * draft->size];
        struct accel_box *box = &draft->box[draft->count];
        MTLAccelerationStructureUserIDInstanceDescriptor one = {0};
        MTLIndirectAccelerationStructureInstanceDescriptor other;
        uint64_t address = 0;

        if (by_address) {
            memcpy(&other, all + i * stride, sizeof(other));
            one.transformationMatrix = other.transformationMatrix;
            one.options = other.options;
            one.mask = other.mask;
            one.intersectionFunctionTableOffset = other.intersectionFunctionTableOffset;
            one.userID = other.userID;
            memcpy(&address, &other.accelerationStructureID, sizeof(address));
        } else {
            memcpy(&one, all + i * stride, size);
            if (one.accelerationStructureIndex < [objects count]) {
                const MTLResourceID name =
                    [(id<MTLAccelerationStructure>)objects[one.accelerationStructureIndex] gpuResourceID];

                memcpy(&address, &name, sizeof(address));
            }
        }
        const uint32_t *object = address != 0 ? structure_at(address) : NULL;
        float *transform = (float *)words;

        if (object == NULL || object[ACCEL_ROOT] == ACCEL_NOTHING) {
            continue;
        }
        if (object[ACCEL_KIND] != ACCEL_OBJECT) {
            *why = "instances of a structure that has instances itself are not implemented";
            return NO;
        }
        read_transform(&one.transformationMatrix, scene.instanceTransformationMatrixLayout,
                       transform + ACCEL_TO_WORLD);
        if (!accel_invert(transform + ACCEL_TO_WORLD, transform + ACCEL_TO_OBJECT)) {
            continue;
        }
        const float *around = (const float *)object + ACCEL_BOX;

        for (unsigned corner = 0; corner < 8; corner++) {
            float p[3] = {around[corner & 1 ? 3 : 0], around[corner & 2 ? 4 : 1], around[corner & 4 ? 5 : 2]};

            move(transform + ACCEL_TO_WORLD, p);
            surround(box, p, corner == 0);
        }
        if (!is_somewhere(box)) {
            continue;
        }
        memcpy(words + ACCEL_OF, &address, sizeof(address));
        words[ACCEL_MASK] = one.mask;
        words[ACCEL_OPTIONS] = one.options;
        words[ACCEL_IDS] = (uint32_t)i;
        words[ACCEL_IDS + 1] = with_id || by_address ? one.userID : 0;
        words[ACCEL_IDS + 2] = one.intersectionFunctionTableOffset;
        words[ACCEL_IDS + 3] = 0;
        draft->count++;
    }
    return YES;
}

BOOL malum_accel_build(void *memory, NSUInteger length, MTLAccelerationStructureDescriptor *descriptor,
                       const char **why) {
    const BOOL scene = is_scene(descriptor);
    const NSUInteger room = primitive_count(descriptor, why);
    uint32_t *head = memory;
    BOOL good = YES;

    if (room == NSNotFound) {
        return NO;
    }
    struct draft draft = {.size = scene ? ACCEL_INSTANCE_WORDS : ACCEL_PRIMITIVE_WORDS,
                          .room = (uint32_t)room};

    draft.words = malloc(MAX(room, 1) * draft.size * 4);
    draft.box = malloc(MAX(room, 1) * sizeof(*draft.box));
    uint32_t *order = malloc(MAX(room, 1) * 4), *node = malloc(MAX(room, 1) * ACCEL_NODE_WORDS * 4);

    if (draft.words == NULL || draft.box == NULL || order == NULL || node == NULL) {
        *why = "no memory to build an acceleration structure in";
        good = NO;
    } else if (scene) {
        good = add_instances(&draft, descriptor, why);
    } else {
        uint32_t number = 0;

        for (MTLAccelerationStructureGeometryDescriptor *one in (
                 (MTLPrimitiveAccelerationStructureDescriptor *)descriptor)
                 .geometryDescriptors) {
            const uint32_t geometry = number++ | (one.opaque ? ACCEL_OPAQUE : 0);

            good = good && ([one isKindOfClass:[MTLAccelerationStructureTriangleGeometryDescriptor class]]
                                ? add_triangles(&draft, (id)one, geometry, why)
                                : add_boxes(&draft, (id)one, geometry, why));
        }
    }
    if (good) {
        uint32_t root;
        const uint32_t nodes = accel_tree(draft.box, draft.count, scene ? 1 : 4, node, order, &root);
        const NSUInteger primitives = ACCEL_HEAD_WORDS + (NSUInteger)nodes * ACCEL_NODE_WORDS;
        const NSUInteger bytes = 4 * (primitives + (NSUInteger)draft.count * draft.size);

        if (bytes > length) {
            *why = "a structure smaller than -accelerationStructureSizesWithDescriptor: said";
            good = NO;
        } else {
            head[ACCEL_KIND] = scene ? ACCEL_SCENE : ACCEL_OBJECT;
            head[ACCEL_ROOT] = root;
            head[ACCEL_NODES] = ACCEL_HEAD_WORDS * 4;
            head[ACCEL_PRIMITIVES] = (uint32_t)(primitives * 4);
            head[ACCEL_COUNT] = draft.count;
            head[ACCEL_BYTES] = (uint32_t)MIN(bytes, UINT32_MAX);
            struct accel_box all = {{0}, {0}};

            for (uint32_t i = 0; i < draft.count; i++) {
                surround(&all, draft.box[i].low, i == 0);
                surround(&all, draft.box[i].high, NO);
                memcpy(head + primitives + (NSUInteger)i * draft.size,
                       &draft.words[(NSUInteger)order[i] * draft.size], draft.size * 4);
            }
            memcpy(head + ACCEL_BOX, &all, sizeof(all));
            memcpy(head + ACCEL_HEAD_WORDS, node, (NSUInteger)nodes * ACCEL_NODE_WORDS * 4);
        }
    }
    free(draft.words);
    free(draft.box);
    free(order);
    free(node);
    return good;
}

NSUInteger malum_accel_used(const void *memory) {
    return ((const uint32_t *)memory)[ACCEL_BYTES];
}

BOOL malum_accel_copy(const void *from, void *to, NSUInteger length) {
    uint64_t address;

    if (malum_accel_used(from) > length) {
        return NO;
    }
    memcpy(&address, (const uint32_t *)to + ACCEL_ADDRESS, sizeof(address));
    memcpy(to, from, malum_accel_used(from));
    memcpy((uint32_t *)to + ACCEL_ADDRESS, &address, sizeof(address));
    return YES;
}
