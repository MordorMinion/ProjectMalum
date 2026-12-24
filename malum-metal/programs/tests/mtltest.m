/* mtltest: compute, a triangle, a texture.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static int bad;
static double now(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
}
#define OK(c, ...)                                                                                           \
    do {                                                                                                     \
        if (c)                                                                                               \
            printf("ok   ");                                                                                 \
        else {                                                                                               \
            printf("FAIL ");                                                                                 \
            bad++;                                                                                           \
        }                                                                                                    \
        printf(__VA_ARGS__);                                                                                 \
        printf("\n");                                                                                        \
        fflush(stdout);                                                                                      \
    } while (0)
int main(void) {
    @autoreleasepool {
        double t = now();
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        OK(d, "device %s, %.0f ms", d.name.UTF8String, now() - t);
        if (!d) return 1;
        printf("     Apple1 %d Apple7 %d Mac2 %d Common3 %d Metal3 %d, argument buffers tier %lu, buffer up "
               "to %lu MB\n",
               [d supportsFamily:1001], [d supportsFamily:1007], [d supportsFamily:2002],
               [d supportsFamily:3003], [d supportsFamily:5001], (unsigned long)d.argumentBuffersSupport,
               (unsigned long)(d.maxBufferLength >> 20));
        NSString *src = @"#include <metal_stdlib>\nusing namespace metal; kernel void add(device const "
                        @"float*a[[buffer(0)]],device const float*b[[buffer(1)]],device "
                        @"float*r[[buffer(2)]],uint i[[thread_position_in_grid]]){r[i]=a[i]+b[i]*2;}"
                         "struct V{float4 p[[position]];float2 t;}; vertex V vs(uint i[[vertex_id]],constant "
                         "float4*v[[buffer(0)]]){V o;o.p=float4(v[i].xy,0,1);o.t=v[i].zw;return o;} fragment "
                         "float4 fs(V i[[stage_in]],constant float4&c[[buffer(0)]]){return c;} fragment "
                         "float4 ft(V i[[stage_in]],texture2d<float>x[[texture(0)]],sampler "
                         "s[[sampler(0)]]){return x.sample(s,i.t);}";
        NSError *e = nil;
        t = now();
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        OK(l, "library from source, %.0f ms %s", now() - t, e.localizedDescription.UTF8String ?: "");
        if (!l) return 1;
        id<MTLCommandQueue> q = [d newCommandQueue];
        OK(q, "queue");
        {
            t = now();
            id<MTLComputePipelineState> p =
                [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"add"] error:&e];
            OK(p,"compute pipeline, %.0f ms %s",now()-t,p?"":e.localizedDescription.UTF8String?:"");
            enum { N = 4096 };
            id<MTLBuffer> a = [d newBufferWithLength:N * 4 options:0],
                          b = [d newBufferWithLength:N * 4 options:0],
                          r = [d newBufferWithLength:N * 4 options:0];
            float *A = a.contents, *B = b.contents, *R = r.contents;
            for (int i = 0; i < N; i++) {
                A[i] = i;
                B[i] = i * .5f;
                R[i] = -1;
            }
            if (p) {
                t = now();
                id<MTLCommandBuffer> m = [q commandBuffer];
                id<MTLComputeCommandEncoder> x = [m computeCommandEncoder];
                [x setComputePipelineState:p];
                [x setBuffer:a offset:0 atIndex:0];
                [x setBuffer:b offset:0 atIndex:1];
                [x setBuffer:r offset:0 atIndex:2];
                [x dispatchThreads:MTLSizeMake(N, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
                [x endEncoding];
                [m commit];
                [m waitUntilCompleted];
                int w = 0;
                for (int i = 0; i < N; i++)
                    w += R[i] != 2.0f * i;
                OK(!w && !m.error, "4096 sums, %d wrong, %.1f ms %s", w, now() - t,
                   m.error.localizedDescription.UTF8String ?: "");
            }
        }
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                               width:64
                                                              height:64
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        id<MTLTexture> rt = [d newTextureWithDescriptor:td], src2 = [d newTextureWithDescriptor:td];
        uint32_t in[64 * 64], out[64 * 64];
        for (int i = 0; i < 4096; i++)
            in[i] = 0xff000000u | (i % 64) * 4 << 16 | (i / 64) * 4 << 8 | 7;
        [src2 replaceRegion:MTLRegionMake2D(0, 0, 64, 64) mipmapLevel:0 withBytes:in bytesPerRow:256];
        for (int k = 0; k < 2; k++) {
            MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
            pd.vertexFunction = [l newFunctionWithName:@"vs"];
            pd.fragmentFunction = [l newFunctionWithName:k ? @"ft" : @"fs"];
            pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
            t = now();
            id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:pd error:&e];
            OK(p, "render pipeline, %.0f ms %s", now() - t, p ? "" : e.localizedDescription.UTF8String ?: "");
            if (!p) continue;
            float tri[] = {-1, -1, 0, 1, 1, -1, 1, 1, -1, 1, 0, 0},
                  quad[] = {-1, -1, 0, 1, 1, -1, 1, 1, -1, 1, 0, 0, 1, 1, 1, 0}, col[] = {1, .5, 0, 1};
            id<MTLCommandBuffer> m = [q commandBuffer];
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
            rp.colorAttachments[0].texture = rt;
            rp.colorAttachments[0].loadAction = MTLLoadActionClear;
            rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            t = now();
            id<MTLRenderCommandEncoder> x = [m renderCommandEncoderWithDescriptor:rp];
            [x setRenderPipelineState:p];
            [x setVertexBytes:k ? quad : tri length:k ? sizeof quad : sizeof tri atIndex:0];
            [x setFragmentBytes:col length:16 atIndex:0];
            if (k) {
                [x setFragmentTexture:src2 atIndex:0];
                [x setFragmentSamplerState:[d newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]]
                                   atIndex:0];
            }
            [x drawPrimitives:k ? MTLPrimitiveTypeTriangleStrip : MTLPrimitiveTypeTriangle
                  vertexStart:0
                  vertexCount:k ? 4 : 3];
            [x endEncoding];
            [m commit];
            [m waitUntilCompleted];
            [rt getBytes:out bytesPerRow:256 fromRegion:MTLRegionMake2D(0, 0, 64, 64) mipmapLevel:0];
            if (k)
                OK(!memcmp(in, out, sizeof in), "textured square is the texture, %.1f ms (%08x %08x)",
                   now() - t, out[0], in[0]);
            else
                OK(out[60 * 64 + 3] == 0xffff8000 && out[3 * 64 + 60] == 0xff0000ff,
                   "triangle, %.1f ms: inside %08x outside %08x", now() - t, out[60 * 64 + 3],
                   out[3 * 64 + 60]);
        }
        printf(bad ? "%d FAILED\n" : "all good\n", bad);
    }
    return bad != 0;
}
