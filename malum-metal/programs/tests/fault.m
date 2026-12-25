/* fault: after a kernel that writes far beyond its threadgroup memory, where the GPU has a page fault, all that comes later
 * works: on the same queue, on a new one, and in a picture; also when there was no memory just after the fault, for which
 * it needs MALUM_GPU_LIMIT=67108864.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "kernel void k(device uint*b[[buffer(0)]],constant uint&at[[buffer(1)]],threadgroup "
     "uint*t[[threadgroup(0)]],"
     " uint i[[thread_position_in_grid]],uint l[[thread_index_in_threadgroup]]){"
     " t[l+at]=i*3; threadgroup_barrier(mem_flags::mem_threadgroup); b[i]=t[l+at]+1; }\n"
     "struct V{float4 p[[position]];};\n"
     "vertex V v(uint i[[vertex_id]]){ V o; o.p=float4(i==1?3:-1,i==2?3:-1,0,1); return o; }\n"
     "fragment float4 f(){ return float4(1,.5,0,1); }";
enum { N = 4096 };
static id<MTLDevice> d;
static id<MTLComputePipelineState> kernel;
static id<MTLRenderPipelineState> draw;
static bool compute(id<MTLCommandQueue> q, bool fault, bool *error) {
    id<MTLBuffer> out = [d newBufferWithLength:N * 4 options:0];
    const uint32_t at = fault ? 1u << 28 : 0;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLComputeCommandEncoder> x = [cb computeCommandEncoder];
    [x setComputePipelineState:kernel];
    [x setBuffer:out offset:0 atIndex:0];
    [x setBytes:&at length:4 atIndex:1];
    [x setThreadgroupMemoryLength:256 atIndex:0];
    [x dispatchThreads:MTLSizeMake(N, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    [x endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    *error = cb.error != nil;
    unsigned wrong = 0;
    for (uint32_t i = 0; i < N; i++)
        wrong += ((uint32_t *)out.contents)[i] != i * 3 + 1;
    return wrong == 0;
}
static bool picture(id<MTLCommandQueue> q, bool *error) {
    MTLTextureDescriptor *td =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                           width:64
                                                          height:64
                                                       mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> t = [d newTextureWithDescriptor:td];
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
    pass.colorAttachments[0].texture = t;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:pass];
    [r setRenderPipelineState:draw];
    [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [r endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    *error = cb.error != nil;
    static uint32_t p[64][64];
    [t getBytes:p bytesPerRow:256 fromRegion:MTLRegionMake2D(0, 0, 64, 64) mipmapLevel:0];
    return (p[0][0] & 0xff00ff) == 0xff && p[0][0] == p[63][63];
}
int main(void) {
    @autoreleasepool {
        NSError *e = nil;
        d = MTLCreateSystemDefaultDevice();
        id<MTLLibrary> lib = [d newLibraryWithSource:src options:nil error:&e];
        kernel = [d newComputePipelineStateWithFunction:[lib newFunctionWithName:@"k"] error:&e];
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
        rd.vertexFunction = [lib newFunctionWithName:@"v"];
        rd.fragmentFunction = [lib newFunctionWithName:@"f"];
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        draw = [d newRenderPipelineStateWithDescriptor:rd error:&e];
        id<MTLCommandQueue> q = [d newCommandQueue];
        if (!kernel || !draw) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        int bad = 0;
        bool error;
        if (!compute(q, false, &error) || error) puts("FAIL before any fault"), bad++;
        for (int round = 0; round < 3; round++) {
            compute(q, true, &error);
            printf("round %d: the kernel with the wrong address: %s\n", round, error ? "error" : "no error");
            if (!error) puts("FAIL a fault without an error"), bad++;
            if (round == 1) q = [d newCommandQueue];
            if (round == 2 && (!picture(q, &error) || error)) puts("FAIL no picture right after it"), bad++;
            for (int k = 0; k < 3; k++)
                if (!compute(q, false, &error) || error)
                    printf("FAIL kernel %d after it, %s\n", k, error ? "with an error" : "no error"), bad++;
            if (!picture(q, &error) || error)
                printf("FAIL the picture after it, %s\n", error ? "with an error" : "no error"), bad++;
        }
        for (int round = 0; round < 24 && getenv("MALUM_GPU_LIMIT"); round++) {
            @autoreleasepool {
                compute(q, true, &error);
                NSMutableArray *held = [NSMutableArray new];
                for (size_t n = 1u << 20; n > 1u << 14; n /= 2)
                    for (id<MTLBuffer> b; held.count < 9000 && (b = [d newBufferWithLength:n options:0]);)
                        [held addObject:b];
                /* a little more is free each time, so that something else is the first that fails */
                for (int k = 0; k < round && held.count; k++)
                    [held removeLastObject];
                const bool right = compute(q, false, &error);
                printf("without memory, round %d: %s, %s\n", round, right ? "right" : "wrong",
                       error ? "error" : "no error");
                if (!right && !error) puts("FAIL work is lost, and nothing says so"), bad++;
            }
            for (int k = 0; k < 2; k++)
                if (!compute(q, false, &error) || error || !picture(q, &error) || error)
                    printf("FAIL with memory again, %s\n", error ? "with an error" : "no error"), bad++;
        }
        puts(bad ? "BAD" : "all good");
        return bad != 0;
    }
}
