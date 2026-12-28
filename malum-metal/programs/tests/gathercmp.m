/* gathercmp: gather_compare(), four comparisons of a depth texture at once, as games use it for soft shadows. Against the same
 * four texels, read one by one and compared by the shader: all comparison functions, offsets, arrays and cubes.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

enum { SIZE = 16, LAYERS = 6, POINTS = 256 };

static NSString *const kSource =
    @"#include <metal_stdlib>\n"
     "using namespace metal;\n"
     "constexpr sampler COMPARE(coord::normalized, address::clamp_to_edge, filter::linear, "
     "compare_func::FUNC);\n"
     /* where Metal's specification puts the four: (0, 1), (1, 1), (1, 0), (0, 0) */
     "constant int2 at[4] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};\n"
     "static bool passes(float reference, float texel) { return RULE; }\n"
     "struct Point { float2 where; float reference; uint layer; };\n"
     "kernel void flat(depth2d<float> t [[texture(0)]], device uint *wrong [[buffer(0)]], const device Point "
     "*p [[buffer(1)]],\n"
     "                 uint i [[thread_position_in_grid]]) {\n"
     "  float4 plain = t.gather_compare(COMPARE, p[i].where, p[i].reference);\n"
     "  float4 moved = t.gather_compare(COMPARE, p[i].where, p[i].reference, int2(2, -3));\n"
     "  float4 depths = t.gather(COMPARE, p[i].where);\n"
     "  int2 low = int2(floor(p[i].where * 16 - 0.5)); uint bad = 0;\n"
     "  for (int k = 0; k < 4; k++) {\n"
     "    float a = t.read(uint2(clamp(low + at[k], 0, 15))), b = t.read(uint2(clamp(low + int2(2, -3) + "
     "at[k], 0, 15)));\n"
     "    bad += plain[k] != float(passes(p[i].reference, a)); bad += moved[k] != "
     "float(passes(p[i].reference, b));\n"
     "    bad += depths[k] != a;\n"
     "  }\n"
     "  wrong[i] = bad;\n"
     "}\n"
     "kernel void layered(depth2d_array<float> t [[texture(0)]], device uint *wrong [[buffer(0)]],\n"
     "                    const device Point *p [[buffer(1)]], uint i [[thread_position_in_grid]]) {\n"
     "  float4 plain = t.gather_compare(COMPARE, p[i].where, p[i].layer, p[i].reference);\n"
     "  float4 moved = t.gather_compare(COMPARE, p[i].where, p[i].layer, p[i].reference, int2(-1, 4));\n"
     "  int2 low = int2(floor(p[i].where * 16 - 0.5)); uint bad = 0;\n"
     "  for (int k = 0; k < 4; k++) {\n"
     "    float a = t.read(uint2(clamp(low + at[k], 0, 15)), p[i].layer);\n"
     "    float b = t.read(uint2(clamp(low + int2(-1, 4) + at[k], 0, 15)), p[i].layer);\n"
     "    bad += plain[k] != float(passes(p[i].reference, a)); bad += moved[k] != "
     "float(passes(p[i].reference, b));\n"
     "  }\n"
     "  wrong[i] = bad;\n"
     "}\n"
     /* the middle of a face, so that no neighbour takes part; compared with gather(), which has the same order */
     "kernel void around(depthcube<float> t [[texture(0)]], device uint *wrong [[buffer(0)]],\n"
     "                   const device Point *p [[buffer(1)]], uint i [[thread_position_in_grid]]) {\n"
     "  float2 q = p[i].where * 1.6 - 0.8; uint f = p[i].layer; float s = f & 1 ? -1 : 1;\n"
     "  float3 d = f < 2 ? float3(s, q) : f < 4 ? float3(q.x, s, q.y) : float3(q, s);\n"
     "  float4 got = t.gather_compare(COMPARE, d, p[i].reference), depths = t.gather(COMPARE, d); uint bad = "
     "0;\n"
     "  for (int k = 0; k < 4; k++) bad += got[k] != float(passes(p[i].reference, depths[k]));\n"
     "  wrong[i] = bad;\n"
     "}\n";

struct point {
    float where[2], reference;
    uint32_t layer;
};

int main(void) {
    @autoreleasepool {
        static const char *const rules[][2] = {
            {"less", "reference < texel"},
            {"less_equal", "reference <= texel"},
            {"greater", "reference > texel"},
            {"greater_equal", "reference >= texel"},
            {"equal", "reference == texel"},
            {"not_equal", "reference != texel"},
            {"always", "true"},
            {"never", "false"},
        };
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queue = [device newCommandQueue];
        srandom(5);

        /* steps of 1/8, so that a reference often equals a texel */
        float texels[LAYERS][SIZE * SIZE];
        for (int l = 0; l < LAYERS; l++)
            for (int i = 0; i < SIZE * SIZE; i++)
                texels[l][i] = (float)(random() % 9) / 8;
        id<MTLTexture> textures[3];
        const MTLTextureType types[3] = {MTLTextureType2D, MTLTextureType2DArray, MTLTextureTypeCube};
        id<MTLCommandBuffer> fill = [queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [fill blitCommandEncoder];
        id<MTLBuffer> from = [device newBufferWithBytes:texels
                                                 length:sizeof texels
                                                options:MTLResourceStorageModeShared];
        for (int k = 0; k < 3; k++) {
            MTLTextureDescriptor *t = [MTLTextureDescriptor new];
            t.textureType = types[k];
            t.pixelFormat = MTLPixelFormatDepth32Float;
            t.width = t.height = SIZE;
            t.arrayLength = k == 1 ? LAYERS : 1;
            t.storageMode = MTLStorageModePrivate;
            t.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
            textures[k] = [device newTextureWithDescriptor:t];
            for (int l = 0; l < (k ? LAYERS : 1); l++)
                [blit copyFromBuffer:from
                           sourceOffset:l * sizeof texels[0]
                      sourceBytesPerRow:SIZE * 4
                    sourceBytesPerImage:sizeof texels[0]
                             sourceSize:MTLSizeMake(SIZE, SIZE, 1)
                              toTexture:textures[k]
                       destinationSlice:l
                       destinationLevel:0
                      destinationOrigin:MTLOriginMake(0, 0, 0)];
        }
        [blit endEncoding];
        [fill commit];

        /* not at the border between two texels, where which four it is depends on rounding */
        id<MTLBuffer> points = [device newBufferWithLength:POINTS * sizeof(struct point)
                                                   options:MTLResourceStorageModeShared];
        struct point *p = points.contents;
        for (int i = 0; i < POINTS; i++)
            p[i] = (struct point){{(random() % 16 + 0.6f + random() % 8 / 10.0f) / SIZE,
                                   (random() % 16 + 0.6f + random() % 8 / 10.0f) / SIZE},
                                  (float)(random() % 9) / 8,
                                  random() % LAYERS};

        int failed = 0;
        for (unsigned r = 0; r < sizeof rules / sizeof *rules; r++) {
            NSError *error = nil;
            NSString *source = [[kSource stringByReplacingOccurrencesOfString:@"FUNC"
                                                                   withString:@(rules[r][0])]
                stringByReplacingOccurrencesOfString:@"RULE"
                                          withString:@(rules[r][1])];
            id<MTLLibrary> library = [device newLibraryWithSource:source options:nil error:&error];
            for (int k = 0; k < 3; k++) {
                NSString *name = @[ @"flat", @"layered", @"around" ][k];
                id<MTLFunction> function = [library newFunctionWithName:name];
                id<MTLComputePipelineState> state =
                    function ? [device newComputePipelineStateWithFunction:function error:&error] : nil;
                if (!state) {
                    printf("BAD  %s, %s: %s\n", name.UTF8String, rules[r][0],
                           error.localizedDescription.UTF8String);
                    failed = 1;
                    continue;
                }
                id<MTLBuffer> wrong = [device newBufferWithLength:POINTS * 4
                                                          options:MTLResourceStorageModeShared];
                memset(wrong.contents, 0xff, POINTS * 4);
                id<MTLCommandBuffer> buffer = [queue commandBuffer];
                id<MTLComputeCommandEncoder> e = [buffer computeCommandEncoder];
                [e setComputePipelineState:state];
                [e setTexture:textures[k] atIndex:0];
                [e setBuffer:wrong offset:0 atIndex:0];
                [e setBuffer:points offset:0 atIndex:1];
                [e dispatchThreads:MTLSizeMake(POINTS, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
                [e endEncoding];
                [buffer commit];
                [buffer waitUntilCompleted];
                unsigned bad = 0, places = 0;
                for (int i = 0; i < POINTS; i++) {
                    const uint32_t n = ((uint32_t *)wrong.contents)[i];
                    bad += n;
                    places += n != 0;
                }
                printf("%s %s, %s: %u wrong comparisons at %u of %d places\n", bad ? "BAD " : "ok  ",
                       name.UTF8String, rules[r][0], bad, places, POINTS);
                failed |= bad != 0;
            }
        }
        puts(failed ? "NOT RIGHT" : "all good");
        return failed;
    }
}
