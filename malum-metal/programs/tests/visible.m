/* visible: how many samples of a draw pass the depth test, as Metal counts them for a program.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal; vertex float4 v(uint i[[vertex_id]],constant "
    @"float&z[[buffer(0)]]){ "
    @"return float4(i==1?3.0:-1.0,i==2?3.0:-1.0,z,1); } fragment float4 f(){ return float4(1,0,0,1); } "
    @"kernel void copy(device "
    @"ulong*a[[buffer(0)]],device ulong*b[[buffer(1)]],uint i[[thread_position_in_grid]]){ b[i]=a[i]+1000; }";
enum { SIZE = 256, ROUNDS = 5 };
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        id<MTLComputePipelineState> copy =
            [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"copy"] error:&e];
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [l newFunctionWithName:@"v"];
        pd.fragmentFunction = [l newFunctionWithName:@"f"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:pd error:&e];
        if (!p || !copy) {
            printf("FAIL no pipeline: %s\n", e.localizedDescription.UTF8String);
            return 2;
        }
        MTLTextureDescriptor *t =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:SIZE
                                                              height:SIZE
                                                           mipmapped:NO];
        t.usage = MTLTextureUsageRenderTarget;
        id<MTLTexture> color = [d newTextureWithDescriptor:t], other = [d newTextureWithDescriptor:t];
        t.pixelFormat = MTLPixelFormatDepth32Float;
        t.storageMode = MTLStorageModePrivate;
        id<MTLTexture> depth = [d newTextureWithDescriptor:t];
        MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new];
        dd.depthCompareFunction = MTLCompareFunctionLess;
        dd.depthWriteEnabled = YES;
        id<MTLDepthStencilState> less = [d newDepthStencilStateWithDescriptor:dd];
        id<MTLCommandQueue> q = [d newCommandQueue];
        /* what is drawn: a rectangle at a depth, and the place and the mode of its result */
        const struct {
            unsigned x, y, w, h;
            float z;
            MTLVisibilityResultMode mode;
            unsigned at;
        } draws[] = {
            {0, 0, 100, 50, 0.5f, MTLVisibilityResultModeCounting, 0}, /* all of 5000 */
            {0, 0, 60, 60, 0.7f, MTLVisibilityResultModeCounting,
             1}, /* behind the first but for 10 rows: 600 */
            {10, 10, 20, 20, 0.9f, MTLVisibilityResultModeBoolean, 2},  /* hidden */
            {10, 10, 20, 20, 0.1f, MTLVisibilityResultModeBoolean, 3},  /* seen */
            {200, 200, 7, 3, 0.5f, MTLVisibilityResultModeCounting, 0}, /* 21 more for the first */
            {0, 200, 9, 9, 0.5f, MTLVisibilityResultModeDisabled, 4},   /* not counted */
            {100, 100, 5, 5, 0.5f, MTLVisibilityResultModeCounting, 5}, /* 25 ... */
            {100, 110, 5, 5, 0.5f, MTLVisibilityResultModeCounting, 5}, /* ... and 25 */
        };
        const uint64_t want[] = {5021, 600, 0, 1, 77, 50};
        int bad = 0;
        id<MTLCommandBuffer> flying[ROUNDS];
        id<MTLBuffer> results[ROUNDS], copies[ROUNDS];
        for (int round = 0; round < ROUNDS; round++) {
            results[round] = [d newBufferWithLength:4096 options:0];
            copies[round] = [d newBufferWithLength:4096 options:0];
            for (int i = 0; i < 8; i++)
                ((uint64_t *)results[round].contents)[i] = 77;
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
            rp.colorAttachments[0].texture = color;
            rp.colorAttachments[0].loadAction = MTLLoadActionClear;
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            rp.depthAttachment.texture = depth;
            rp.depthAttachment.loadAction = MTLLoadActionClear;
            rp.depthAttachment.clearDepth = 1;
            rp.visibilityResultBuffer = results[round];
            id<MTLCommandBuffer> c = flying[round] = [q commandBuffer];
            id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:rp];
            [r setRenderPipelineState:p];
            [r setDepthStencilState:less];
            for (unsigned i = 0; i < sizeof draws / sizeof *draws; i++) {
                [r setVisibilityResultMode:draws[i].mode offset:draws[i].at * 8];
                [r setScissorRect:(MTLScissorRect){draws[i].x, draws[i].y, draws[i].w, draws[i].h}];
                [r setVertexBytes:&draws[i].z length:4 atIndex:0];
                [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            }
            [r endEncoding];
            /* once the GPU itself reads the results in the same command buffer */
            if (round == 1) {
                id<MTLComputeCommandEncoder> k = [c computeCommandEncoder];
                [k setComputePipelineState:copy];
                [k setBuffer:results[round] offset:0 atIndex:0];
                [k setBuffer:copies[round] offset:0 atIndex:1];
                [k dispatchThreads:MTLSizeMake(6, 1, 1) threadsPerThreadgroup:MTLSizeMake(6, 1, 1)];
                [k endEncoding];
            }
            /* a blit reads them, there and in the next command buffer; or one that has nothing to do with them */
            if (round == 4) {
                [c commit];
                c = flying[round] = [q commandBuffer];
            }
            if (round >= 2) {
                id<MTLBlitCommandEncoder> b = [c blitCommandEncoder];
                if (round == 3) [b copyFromTexture:color toTexture:other];
                [b copyFromBuffer:round == 3 ? copies[0] : results[round]
                         sourceOffset:0
                             toBuffer:copies[round]
                    destinationOffset:0
                                 size:48];
                [b endEncoding];
            }
            [c commit];
        }
        for (int round = 0; round < ROUNDS; round++) {
            const bool copying = round == 1 || round == 2 || round == 4;
            const uint64_t more = round == 1 ? 1000 : 0;
            [flying[round] waitUntilCompleted];
            const uint64_t *got = results[round].contents, *copied = copies[round].contents;
            for (int i = 0; i < 6; i++)
                if (got[i] != want[i] || (copying && copied[i] != want[i] + more)) {
                    printf("FAIL round %d, result %d: %llu for %llu, the GPU read %llu\n", round, i, got[i],
                           want[i], copied[i]);
                    bad++;
                }
        }
        printf("%s\n", bad ? "FAIL" : "all good");
        return bad ? 1 : 0;
    }
}
