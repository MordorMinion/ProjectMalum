/* stacks: shaders with large arrays of their own, which lie in memory, in many jobs that overlap: kernels, vertex and fragment
 * functions at the same time, with stacks of different sizes. All threads must keep their own numbers.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

enum { SIZE = 128, POINTS = SIZE * SIZE, ROUNDS = 60 };
/* fills an array in an order that the compiler cannot see through, and folds it: a different sum for every seed */
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "template<int N> static uint work(uint seed,constant uint*order){ uint a[N]; for(int i=0;i<N;i++) "
     "a[order[i]%N]=seed*2654435761u+i;\n"
     " uint s=seed; for(int k=0;k<3;k++) for(int i=0;i<N;i++){ uint j=(s>>7)%N; "
     "s=s*1664525u+a[j]+1013904223u; a[j]^=s; } return s; }\n"
     "kernel void small(device uint*o[[buffer(0)]],constant uint*order[[buffer(1)]],constant "
     "uint&seed[[buffer(2)]],uint i[[thread_position_in_grid]]){ o[i]=work<64>(seed+i,order); }\n"
     "kernel void large(device uint*o[[buffer(0)]],constant uint*order[[buffer(1)]],constant "
     "uint&seed[[buffer(2)]],uint i[[thread_position_in_grid]]){ o[i]=work<256>(seed+i,order); }\n"
     "struct V{ float4 p[[position]]; float s[[point_size]]; uint a[[flat]]; uint b[[flat]]; };\n"
     "vertex V v(uint i[[vertex_id]],constant uint*order[[buffer(1)]],constant uint&seed[[buffer(2)]]){ "
     "uint2 q(i%128,i/128);\n"
     " return V{float4((float2(q)+0.5)/64*float2(1,-1)+float2(-1,1),0,1),1,work<64>(seed+i,order),seed+i}; "
     "}\n"
     "struct F{ uint4 c[[color(0)]]; };\n"
     "fragment F f(V in[[stage_in]],constant uint*order[[buffer(1)]]){ return "
     "F{uint4(in.a,work<256>(in.b,order),in.b,0)}; }\n";
static uint32_t work(uint32_t seed, const uint32_t *order, int n) {
    uint32_t a[256], s = seed;
    for (int i = 0; i < n; i++)
        a[order[i] % n] = seed * 2654435761u + i;
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < n; i++) {
            const uint32_t j = (s >> 7) % n;
            s = s * 1664525u + a[j] + 1013904223u;
            a[j] ^= s;
        }
    return s;
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queues[2] = {[d newCommandQueue], [d newCommandQueue]};
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        id<MTLComputePipelineState> small =
            l ? [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"small"] error:&e] : nil;
        id<MTLComputePipelineState> large =
            l ? [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"large"] error:&e] : nil;
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [l newFunctionWithName:@"v"];
        pd.fragmentFunction = [l newFunctionWithName:@"f"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Uint;
        pd.inputPrimitiveTopology = MTLPrimitiveTopologyClassPoint;
        id<MTLRenderPipelineState> p = l ? [d newRenderPipelineStateWithDescriptor:pd error:&e] : nil;
        if (!small || !large || !p) {
            printf("FAIL no pipeline: %s\n", e.localizedDescription.UTF8String);
            return 2;
        }
        uint32_t order[256];
        for (unsigned i = 0; i < 256; i++)
            order[i] = i * 77 % 256; /* each number once, also modulo 64 */
        id<MTLBuffer> outs[ROUNDS];
        id<MTLCommandBuffer> last[2];
        for (unsigned r = 0; r < ROUNDS; r++) {
            const uint32_t seed = r * 1000003u;
            id<MTLCommandBuffer> c = [queues[r % 2] commandBuffer];
            outs[r] = [d newBufferWithLength:POINTS * 16 options:0];
            if (r % 3 < 2) {
                id<MTLComputeCommandEncoder> k = [c computeCommandEncoder];
                [k setComputePipelineState:r % 3 ? large : small];
                [k setBuffer:outs[r] offset:0 atIndex:0];
                [k setBytes:order length:sizeof order atIndex:1];
                [k setBytes:&seed length:4 atIndex:2];
                [k dispatchThreads:MTLSizeMake(POINTS, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
                [k endEncoding];
            } else {
                MTLTextureDescriptor *t =
                    [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Uint
                                                                       width:SIZE
                                                                      height:SIZE
                                                                   mipmapped:NO];
                t.usage = MTLTextureUsageRenderTarget;
                t.storageMode = MTLStorageModePrivate;
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
                rp.colorAttachments[0].texture = [d newTextureWithDescriptor:t];
                rp.colorAttachments[0].loadAction = MTLLoadActionClear;
                rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> x = [c renderCommandEncoderWithDescriptor:rp];
                [x setRenderPipelineState:p];
                [x setVertexBytes:order length:sizeof order atIndex:1];
                [x setVertexBytes:&seed length:4 atIndex:2];
                [x setFragmentBytes:order length:sizeof order atIndex:1];
                [x drawPrimitives:MTLPrimitiveTypePoint vertexStart:0 vertexCount:POINTS];
                [x endEncoding];
                id<MTLBlitCommandEncoder> b = [c blitCommandEncoder];
                [b copyFromTexture:rp.colorAttachments[0].texture
                                 sourceSlice:0
                                 sourceLevel:0
                                sourceOrigin:MTLOriginMake(0, 0, 0)
                                  sourceSize:MTLSizeMake(SIZE, SIZE, 1)
                                    toBuffer:outs[r]
                           destinationOffset:0
                      destinationBytesPerRow:SIZE * 16
                    destinationBytesPerImage:0];
                [b endEncoding];
            }
            [c commit];
            last[r % 2] = c;
        }
        unsigned bad = 0, checked = 0;
        for (unsigned i = 0; i < 2; i++) {
            [last[i] waitUntilCompleted];
            if (last[i].error) {
                printf("FAIL %s\n", last[i].error.localizedDescription.UTF8String);
                bad++;
            }
        }
        for (unsigned r = 0; r < ROUNDS; r++) {
            const uint32_t seed = r * 1000003u, *got = outs[r].contents;
            unsigned wrong = 0;
            for (unsigned i = 0; i < POINTS; i++) {
                if (r % 3 == 2) {
                    wrong += got[i * 4] != work(seed + i, order, 64) ||
                             got[i * 4 + 1] != work(seed + i, order, 256) || got[i * 4 + 2] != seed + i;
                } else {
                    wrong += got[i] != work(seed + i, order, r % 3 ? 256 : 64);
                }
                checked++;
            }
            if (wrong && bad++ < 5)
                printf("round %u (%s): %u of %u wrong\n", r,
                       r % 3 == 2 ? "draw"
                       : r % 3    ? "large"
                                  : "small",
                       wrong, POINTS);
        }
        printf("%u threads' results: %s\n", checked, bad ? "FAIL" : "all good");
        return bad != 0;
    }
}
