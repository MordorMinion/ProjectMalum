/* Metal's reflection of a pipeline: the arguments of its functions, as objects of Metal's own classes.
 *
 * SPDX-License-Identifier: MIT */
#import "reflection.h"

#include <objc/runtime.h>

/* Metal's own, not in its headers */
@interface NSObject (MalumReflection)
- (id)initWithName:(NSString *)name
                type:(NSUInteger)type
              access:(NSUInteger)access
            isActive:(BOOL)active
       locationIndex:(NSUInteger)index
           arraySize:(NSUInteger)count
            dataType:(NSUInteger)data
         pixelFormat:(NSUInteger)pixels
             aluType:(NSUInteger)alu
    isConstantBuffer:(BOOL)constant
            dataSize:(NSUInteger)size
           alignment:(NSUInteger)alignment;
- (id)initWithName:(NSString *)name
            access:(NSUInteger)access
          isActive:(BOOL)active
     locationIndex:(NSUInteger)index
         arraySize:(NSUInteger)count
          dataType:(NSUInteger)data
       textureType:(NSUInteger)type
    isDepthTexture:(BOOL)depth;
- (id)initWithName:(NSString *)name
              type:(NSUInteger)type
            access:(NSUInteger)access
             index:(NSUInteger)index
            active:(BOOL)active
       arrayLength:(NSUInteger)count;
- (void)setVertexDescriptorBuffer:(BOOL)is;
@end

static BOOL starts(const char *text, const char *with) {
    return !strncmp(text, with, strlen(with));
}
/* The MTLDataType of a type as it is written, with its size and alignment; a struct for whatever is not simple */
static NSUInteger data_type(const char *name, NSUInteger *size) {
    static const struct {
        const char *name;
        NSUInteger type, size;
    } simple[] = {
        {"float", MTLDataTypeFloat, 4}, {"half", MTLDataTypeHalf, 2},   {"int", MTLDataTypeInt, 4},
        {"uint", MTLDataTypeUInt, 4},   {"short", MTLDataTypeShort, 2}, {"ushort", MTLDataTypeUShort, 2},
        {"char", MTLDataTypeChar, 1},   {"uchar", MTLDataTypeUChar, 1}, {"bool", MTLDataTypeBool, 1}};
    *size = 0;
    for (size_t i = 0; name && i < sizeof simple / sizeof *simple; i++) {
        const size_t n = strlen(simple[i].name);
        if (strncmp(name, simple[i].name, n)) continue;
        const char *rest = name + n;
        const unsigned count = *rest ? rest[0] - '0' : 1;
        if (!*rest || (count >= 2 && count <= 4 && !rest[1])) {
            *size = simple[i].size * (count == 3 ? 4 : count);
            return simple[i].type + count - 1;
        }
        if (count >= 2 && count <= 4 && rest[1] == 'x' && rest[2] >= '2' && rest[2] <= '4' && !rest[3] &&
            simple[i].size > 1 && i < 2) {
            const unsigned rows = rest[2] - '0';
            *size = count * simple[i].size * (rows == 3 ? 4 : rows);
            return (i ? MTLDataTypeHalf2x2 : MTLDataTypeFloat2x2) + 3 * (count - 2) + rows - 2;
        }
    }
    return MTLDataTypeStruct;
}
/* "texture2d_array<uint, read>" */
static void texture_type(const char *name, NSUInteger *type, NSUInteger *data, BOOL *depth) {
    static const struct {
        const char *name;
        NSUInteger type;
    } shapes[] = {{"1d_array<", MTLTextureType1DArray},
                  {"1d<", MTLTextureType1D},
                  {"2d_ms_array<", MTLTextureType2DMultisampleArray},
                  {"2d_ms<", MTLTextureType2DMultisample},
                  {"2d_array<", MTLTextureType2DArray},
                  {"2d<", MTLTextureType2D},
                  {"cube_array<", MTLTextureTypeCubeArray},
                  {"cube<", MTLTextureTypeCube},
                  {"3d<", MTLTextureType3D},
                  {"_buffer<", MTLTextureTypeTextureBuffer}};
    *type = MTLTextureType2D, *data = MTLDataTypeFloat, *depth = NO;
    if (!name) return;
    const char *at = strstr(name, "texture"), *deep = strstr(name, "depth");
    *depth = !at && deep;
    if (!at && !deep) return;
    at = at ? at + 7 : deep + 5;
    for (size_t i = 0; i < sizeof shapes / sizeof *shapes; i++)
        if (starts(at, shapes[i].name)) *type = shapes[i].type;
    if ((at = strchr(at, '<'))) {
        char texel[16];
        NSUInteger size;
        snprintf(texel, sizeof texel, "%.*s", (int)strcspn(at + 1, ",> "), at + 1);
        const NSUInteger t = data_type(texel, &size);
        if (t != MTLDataTypeStruct) *data = t;
    }
}
static NSArray *bindings(const struct rwa_argument *a, unsigned count) {
    NSMutableArray *list = [NSMutableArray array];
    for (unsigned i = 0; i < count; i++) {
        NSString *name = a[i].name ? [NSString stringWithUTF8String:a[i].name] : @"";
        const NSUInteger access = a[i].write
                                      ? a[i].read ? MTLArgumentAccessReadWrite : MTLArgumentAccessWriteOnly
                                      : MTLArgumentAccessReadOnly;
        id made = nil;
        if (a[i].kind == MTLArgumentTypeTexture) {
            NSUInteger type, data;
            BOOL depth;
            texture_type(a[i].type_name, &type, &data, &depth);
            made = [[objc_getClass("MTLTextureBindingInternal") alloc] initWithName:name
                                                                             access:access
                                                                           isActive:a[i].used
                                                                      locationIndex:a[i].index
                                                                          arraySize:1
                                                                           dataType:data
                                                                        textureType:type
                                                                     isDepthTexture:depth];
        } else if (a[i].kind == MTLArgumentTypeSampler) {
            made = [[objc_getClass("MTLBindingInternal") alloc] initWithName:name
                                                                        type:a[i].kind
                                                                      access:access
                                                                       index:a[i].index
                                                                      active:a[i].used
                                                                 arrayLength:1];
        } else {
            NSUInteger size;
            const NSUInteger data = data_type(a[i].type_name, &size);
            if (a[i].size) size = a[i].size;
            made = [[objc_getClass("MTLBufferBindingInternal") alloc] initWithName:name
                                                                              type:a[i].kind
                                                                            access:access
                                                                          isActive:a[i].used
                                                                     locationIndex:a[i].index
                                                                         arraySize:1
                                                                          dataType:data
                                                                       pixelFormat:0
                                                                           aluType:0
                                                                  isConstantBuffer:a[i].constant != 0
                                                                          dataSize:size
                                                                         alignment:MAX(1, MIN(size, 16))];
        }
        if (made) [list addObject:made];
        [made release];
    }
    return list;
}
/* What Metal says of a buffer that vertices come out of */
static NSArray *streams_of(unsigned streams, MTLVertexDescriptor *descriptor) {
    NSMutableArray *list = [NSMutableArray array];
    for (unsigned i = 0; i < 31; i++) {
        if (!(streams >> i & 1)) continue;
        const NSUInteger stride = descriptor.layouts[i].stride;
        id made = [[objc_getClass("MTLBufferBindingInternal") alloc]
                initWithName:[NSString stringWithFormat:@"vertexBuffer.%u", i]
                        type:MTLArgumentTypeBuffer
                      access:MTLArgumentAccessReadOnly
                    isActive:YES
               locationIndex:i
                   arraySize:1
                    dataType:MTLDataTypeNone
                 pixelFormat:0
                     aluType:0
            isConstantBuffer:NO
                    dataSize:stride == NSUIntegerMax ? 0 : stride
                   alignment:4];
        [made setVertexDescriptorBuffer:YES];
        if (made) [list addObject:made];
        [made release];
    }
    return list;
}
static void put(id object, const char *name, id value) {
    Ivar ivar = class_getInstanceVariable(object_getClass(object), name);
    if (ivar && !object_getIvar(object, ivar)) object_setIvar(object, ivar, [value retain]);
}
static id empty(const char *name) {
    Class class = objc_getClass(name);
    return class ? [class_createInstance(class, 0) autorelease] : nil;
}
id malum_render_reflection(const struct rwa_argument *vertex, unsigned vertices, unsigned streams,
                           MTLVertexDescriptor *descriptor, const struct rwa_argument *fragment,
                           unsigned fragments, NSData *vertex_told, NSData *fragment_told) {
    id made = empty("MTLRenderPipelineReflectionInternal");
    if (!made) return nil;
    NSArray *v = [streams_of(streams, descriptor) arrayByAddingObjectsFromArray:bindings(vertex, vertices)];
    NSArray *f = bindings(fragment, fragments);
    put(made, "_vertexBindings", v);
    put(made, "_fragmentBindings", f);
    put(made, "_vertexArguments", v); /* a binding is an MTLArgument too */
    put(made, "_fragmentArguments", f);
    put(made, "_vertexPluginReturnData", vertex_told);
    put(made, "_fragmentPluginReturnData", fragment_told);
    return made;
}
id malum_compute_reflection(const struct rwa_argument *argument, unsigned count, NSData *told) {
    id made = empty("MTLComputePipelineReflectionInternal");
    if (!made) return nil;
    NSArray *list = bindings(argument, count);
    put(made, "_bindings", list);
    put(made, "_arguments", list);
    put(made, "_pluginReturnData", told);
    return made;
}
