/* names: argument buffers that the program fills without an encoder, with addresses of buffers and the numbers of textures and
 * samplers.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <Metal/MTLResource.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "struct A{device float*o;constant float4&add;texture2d<float> t;sampler s;float scale;device "
     "float*unused;};\n"
     "kernel void k(constant A&a[[buffer(0)]],uint i[[thread_position_in_grid]]){ "
     "float4 c=a.t.sample(a.s,float2((i%4+0.5)/4+1,0.5),level(0)); a.o[i]=c.x*a.scale+a.add.x+float(i); }\n"
     /* the same buffer written by a kernel */
     "kernel void fill(device ulong*to[[buffer(0)]],constant ulong*from[[buffer(1)]],uint "
     "i[[thread_position_in_grid]]){ to[i]=from[i]; }\n"
     "struct F{texture2d<float> t[[id(0)]];sampler s[[id(1)]];constant float4*tint[[id(2)]];};\n"
     "vertex float4 v(uint i[[vertex_id]]){ return float4(i==1?3:-1,i==2?3:-1,0,1); }\n"
     "fragment float4 f(float4 p[[position]],constant F&a[[buffer(2)]]){ return "
     "a.t.sample(a.s,p.xy/16)*a.tint[1]; }";
struct A {
    uint64_t o, add;
    MTLResourceID t, s;
    float scale, pad;
    uint64_t unused;
};
struct F {
    MTLResourceID t, s;
    uint64_t tint;
};
static int bad;
static void say(BOOL ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    bad += !ok;
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        if (!l) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        id<MTLComputePipelineState> k = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"k"]
                                                                         error:&e];
        id<MTLComputePipelineState> fill =
            [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"fill"] error:&e];
        if (!k || !fill) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        id<MTLTexture> t[2];
        for (int i = 0; i < 2; i++) {
            MTLTextureDescriptor *td =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                   width:4
                                                                  height:4
                                                               mipmapped:NO];
            td.usage = MTLTextureUsageShaderRead;
            t[i] = [d newTextureWithDescriptor:td];
            float px[16][4];
            for (int n = 0; n < 16; n++)
                for (int c = 0; c < 4; c++)
                    px[n][c] = (i + 1) * 10 + n % 4 + (n / 4 + c) / 100.f;
            [t[i] replaceRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0 withBytes:px bytesPerRow:64];
        }
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.supportArgumentBuffers = YES;
        sd.sAddressMode = MTLSamplerAddressModeRepeat;
        id<MTLSamplerState> repeat = [d newSamplerStateWithDescriptor:sd];
        sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
        id<MTLSamplerState> clamp = [d newSamplerStateWithDescriptor:sd];
        id<MTLBuffer> out = [d newBufferWithLength:256 options:0], add = [d newBufferWithLength:64 options:0],
                      args = [d newBufferWithLength:1024 options:0];
        ((float *)add.contents)[4] = 100;
        ((float *)add.contents)[8] = 1000;
        say(out.gpuAddress != 0 && add.gpuAddress != 0 && out.gpuAddress != add.gpuAddress,
            "buffers have addresses");
        say(t[0].gpuResourceID._impl != t[1].gpuResourceID._impl &&
                repeat.gpuResourceID._impl != clamp.gpuResourceID._impl && t[0].gpuResourceID._impl != 0,
            "textures and samplers have numbers of their own");

        /* two sets in one buffer, one after the other, with addresses in the middle of buffers */
        for (int i = 0; i < 2; i++) {
            struct A *a = (struct A *)((char *)args.contents + 256 * i);
            *a = (struct A){.o = out.gpuAddress + 64 * i,
                            .add = add.gpuAddress + 16 * (i + 1),
                            .t = t[i].gpuResourceID,
                            .s = (i ? clamp : repeat).gpuResourceID,
                            .scale = i + 1};
        }
        for (int how = 0; how < 2; how++) {
            id<MTLBuffer> use = args;
            memset(out.contents, 0, 256);
            id<MTLCommandBuffer> c = [q commandBuffer];
            id<MTLComputeCommandEncoder> x = [c computeCommandEncoder];
            if (how) {
                use = [d newBufferWithLength:1024 options:MTLResourceStorageModePrivate];
                [x setComputePipelineState:fill];
                [x setBuffer:use offset:0 atIndex:0];
                [x setBuffer:args offset:0 atIndex:1];
                [x dispatchThreads:MTLSizeMake(128, 1, 1) threadsPerThreadgroup:MTLSizeMake(32, 1, 1)];
            }
            [x setComputePipelineState:k];
            [x useResource:out usage:MTLResourceUsageWrite];
            [x useResource:add usage:MTLResourceUsageRead];
            for (int i = 0; i < 2; i++) {
                [x useResource:t[i] usage:MTLResourceUsageRead];
                [x setBuffer:use offset:256 * i atIndex:0];
                [x dispatchThreads:MTLSizeMake(8, 1, 1) threadsPerThreadgroup:MTLSizeMake(8, 1, 1)];
            }
            [x endEncoding];
            [c commit];
            [c waitUntilCompleted];
            int wrong = 0;
            for (int i = 0; i < 2; i++)
                for (int n = 0; n < 8; n++) {
                    const float texel = (i + 1) * 10 + (i ? 3 : n % 4) + 0.02f,
                                want = texel * (i + 1) + (i ? 1000 : 100) + n;
                    const float have = ((float *)out.contents)[16 * i + n];
                    if (fabsf(have - want) > 0.01f && wrong++ < 3)
                        printf("     set %d, thread %d: %f, not %f\n", i, n, have, want);
                }
            say(wrong == 0, how ? "sets that a kernel has written before"
                                : "two sets in one buffer that the program has written");
        }

        /* and in a fragment function, changed between two command buffers */
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
        rd.vertexFunction = [l newFunctionWithName:@"v"];
        rd.fragmentFunction = [l newFunctionWithName:@"f"];
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
        id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:rd error:&e];
        if (!p) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                               width:16
                                                              height:16
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget;
        id<MTLTexture> target = [d newTextureWithDescriptor:td];
        for (int i = 0; i < 4; i++)
            ((float *)add.contents)[4 + i] = i + 1;
        int wrong = 0;
        for (int i = 0; i < 2; i++) {
            *(struct F *)args.contents =
                (struct F){.t = t[i].gpuResourceID, .s = clamp.gpuResourceID, .tint = add.gpuAddress};
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
            rp.colorAttachments[0].texture = target;
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLCommandBuffer> c = [q commandBuffer];
            id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:rp];
            [r setRenderPipelineState:p];
            [r setFragmentBuffer:args offset:0 atIndex:2];
            [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [r endEncoding];
            [c commit];
            [c waitUntilCompleted];
            float px[16][16][4];
            [target getBytes:px bytesPerRow:256 fromRegion:MTLRegionMake2D(0, 0, 16, 16) mipmapLevel:0];
            for (int n = 0; n < 256; n++)
                for (int ch = 0; ch < 4; ch++) {
                    const float want = ((i + 1) * 10 + n % 16 / 4 + (n / 16 / 4 + ch) / 100.f) * (ch + 1);
                    if (fabsf(px[n / 16][n % 16][ch] - want) > 0.01f && wrong++ < 3)
                        printf("     pixel %d channel %d: %f, not %f\n", n, ch, px[n / 16][n % 16][ch], want);
                }
        }
        say(wrong == 0, "in a fragment function, with other contents for the next command buffer");
    }
    printf(bad ? "%d BAD\n" : "all good\n", bad);
    return bad != 0;
}
