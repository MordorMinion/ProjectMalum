/* arrays: arrays of textures, samplers and buffers in an argument buffer, indexed by the shader, with other things around them.
 *
 * The argument buffer is written by an encoder made from the function, and by one made from a list of descriptors.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <math.h>

enum { TEXTURES = 5, BUFFERS = 3, THREADS = 60 };

static NSString *const kSource =
    @"#include <metal_stdlib>\n"
     "using namespace metal;\n"
     "struct Set {\n"
     "    texture2d<float> before [[id(0)]];\n"
     "    array<texture2d<float>, 5> t [[id(1)]];\n"
     "    device float4 *out [[id(6)]];\n"
     "    array<sampler, 2> s [[id(7)]];\n"
     "    constant float4 *b [[id(9)]][3];\n"
     "    array<texture2d<float, access::write>, 2> w [[id(12)]];\n"
     "};\n"
     /* sampled at x = 1.25: repeated, that is the first of two texels, and at the edge the second */
     "kernel void k(constant Set &s [[buffer(0)]], uint i [[thread_position_in_grid]]) {\n"
     "    float4 c = s.t[i % 5].sample(s.s[i / 5 % 2], float2(1.25, 0.5), level(0));\n"
     "    float4 next = s.t[(i + 1) % 4 + 1].read(uint2(0));\n"
     "    s.out[i] = float4(c.x, next.x, s.b[i % 3][1].x, s.before.read(uint2(0)).x);\n"
     "    s.w[i % 2].write(float4(i % 2 + 0.5), uint2(0));\n"
     "}\n";

/* The encoder that a program makes without a function: the arrays are one descriptor each */
static id<MTLArgumentEncoder> encoder_of_descriptors(id<MTLDevice> d) {
    static const struct {
        MTLDataType type;
        int index, length;
        MTLArgumentAccess access;
    } m[] = {
        {MTLDataTypeTexture, 0, 0, MTLArgumentAccessReadOnly},
        {MTLDataTypeTexture, 1, TEXTURES, MTLArgumentAccessReadOnly},
        {MTLDataTypePointer, 6, 0, MTLArgumentAccessReadWrite},
        {MTLDataTypeSampler, 7, 2, MTLArgumentAccessReadOnly},
        {MTLDataTypePointer, 9, BUFFERS, MTLArgumentAccessReadOnly},
        {MTLDataTypeTexture, 12, 2, MTLArgumentAccessWriteOnly},
    };
    NSMutableArray *list = [NSMutableArray array];
    for (unsigned i = 0; i < sizeof(m) / sizeof(m[0]); i++) {
        MTLArgumentDescriptor *a = [MTLArgumentDescriptor argumentDescriptor];
        a.dataType = m[i].type;
        a.index = m[i].index;
        a.arrayLength = m[i].length;
        a.access = m[i].access;
        if (m[i].type == MTLDataTypeTexture) a.textureType = MTLTextureType2D;
        [list addObject:a];
    }
    return [d newArgumentEncoderWithArguments:list];
}

static int check(id<MTLDevice> d, bool from_function) {
    @autoreleasepool {
        NSError *error = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:kSource options:nil error:&error];
        id<MTLFunction> f = [l newFunctionWithName:@"k"];
        id<MTLComputePipelineState> p = f ? [d newComputePipelineStateWithFunction:f error:&error] : nil;
        if (!p) {
            printf("FAIL no pipeline: %s\n", error.localizedDescription.UTF8String);
            return 1;
        }
        id<MTLArgumentEncoder> a =
            from_function ? [f newArgumentEncoderWithBufferIndex:0] : encoder_of_descriptors(d);
        if (a.encodedLength != 14 * 8) {
            printf("FAIL the encoder %s has %lu bytes\n",
                   from_function ? "of the function" : "of descriptors", (unsigned long)a.encodedLength);
            return 1;
        }
        id<MTLBuffer> set = [d newBufferWithLength:a.encodedLength options:0];
        [a setArgumentBuffer:set offset:0];

        id<MTLComputeCommandEncoder> e = nil;
        id<MTLCommandBuffer> c = [[d newCommandQueue] commandBuffer];
        e = [c computeCommandEncoder];
        [e setComputePipelineState:p];
        [e setBuffer:set offset:0 atIndex:0];
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float
                                                               width:2
                                                              height:1
                                                           mipmapped:NO];
        id<MTLTexture> written[2];
        /* an argument buffer does not keep what is in it alive */
        NSMutableArray *used = [NSMutableArray array];
        for (int i = 0; i <= TEXTURES; i++) {
            /* texture i has i and i + 0.5, and the one before the array 50 */
            const float texels[2] = {i ? i : 50, i + 0.5f};
            id<MTLTexture> t = [d newTextureWithDescriptor:td];
            [t replaceRegion:MTLRegionMake2D(0, 0, 2, 1) mipmapLevel:0 withBytes:texels bytesPerRow:8];
            [used addObject:t];
            [a setTexture:t atIndex:i];
            [e useResource:t usage:MTLResourceUsageRead];
        }
        td.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead;
        for (int i = 0; i < 2; i++) {
            MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
            sd.supportArgumentBuffers = YES;
            sd.sAddressMode = i ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
            [used addObject:[d newSamplerStateWithDescriptor:sd]];
            [a setSamplerState:used.lastObject atIndex:7 + i];
            written[i] = [d newTextureWithDescriptor:td];
            [a setTexture:written[i] atIndex:12 + i];
            [e useResource:written[i] usage:MTLResourceUsageWrite];
        }
        id<MTLBuffer> out = [d newBufferWithLength:THREADS * 16 options:0];
        [a setBuffer:out offset:0 atIndex:6];
        [e useResource:out usage:MTLResourceUsageWrite];
        for (int i = 0; i < BUFFERS; i++) {
            const float value[8] = {0, 0, 0, 0, 100 + i};
            id<MTLBuffer> b = [d newBufferWithBytes:value length:32 options:0];
            [used addObject:b];
            [a setBuffer:b offset:0 atIndex:9 + i];
            [e useResource:b usage:MTLResourceUsageRead];
        }
        [e dispatchThreads:MTLSizeMake(THREADS, 1, 1) threadsPerThreadgroup:MTLSizeMake(THREADS, 1, 1)];
        [e endEncoding];
        [c commit];
        [c waitUntilCompleted];
        [used removeAllObjects];

        int bad = c.status != MTLCommandBufferStatusCompleted;
        if (bad) printf("FAIL %s\n", c.error.localizedDescription.UTF8String);
        const float(*got)[4] = out.contents;
        for (int i = 0; i < THREADS && bad < 5; i++) {
            const float want[4] = {i % 5 + 1 + (i / 5 % 2 ? 0.5f : 0), (i + 1) % 4 + 2, 100 + i % 3, 50};
            if (memcmp(got[i], want, 16)) {
                printf("FAIL thread %d: %g %g %g %g, not %g %g %g %g\n", i, got[i][0], got[i][1], got[i][2],
                       got[i][3], want[0], want[1], want[2], want[3]);
                bad++;
            }
        }
        for (int i = 0; i < 2; i++) {
            float value = 0;
            [written[i] getBytes:&value bytesPerRow:8 fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
            if (value != i + 0.5f) {
                printf("FAIL written texture %d has %g\n", i, value);
                bad++;
            }
        }
        return bad;
    }
}

int main(void) {
    id<MTLDevice> d = MTLCreateSystemDefaultDevice();
    const int bad = check(d, true) + check(d, false);
    if (!bad) printf("all good\n");
    return bad != 0;
}
