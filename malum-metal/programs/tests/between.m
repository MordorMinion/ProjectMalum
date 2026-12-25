/* between: buffers that change between two draws into the same picture, as OpenGL programs do it with glBufferSubData(). Each
 * draw fills one cell, and what it reads always lies in the same place: by a copy, a chain of them, or a kernel, read by the
 * vertex shader, as indices, or by the fragment shader, which runs after all of the vertex work of a pass.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "struct S{uint cell;float r;};struct V{float4 p[[position]];float r[[flat]];};\n"
     "constant uint W=20;\n"
     "static float4 corner(uint cell,uint k){"
     " return float4((float2(cell%W,cell/W)+float2(k&1,k>>1))/W*2-1,0,1)*float4(1,-1,1,1); }\n"
     "vertex V one(uint i[[vertex_id]],device const S*s[[buffer(0)]]){"
     " V o; o.p=corner(s->cell,i); o.r=s->r; return o; }\n"
     /* the index says which cell and corner it is */
     "vertex V by(uint i[[vertex_id]]){ V o; o.p=corner(i>>2,i&3); o.r=float(i>>2)*3+1; return o; }\n"
     "vertex V at(uint i[[vertex_id]],constant uint&cell[[buffer(0)]]){"
     " V o; o.p=corner(cell,i); o.r=0; return o; }\n"
     "fragment float4 plain(V i[[stage_in]]){ return float4(i.r); }\n"
     "fragment float4 late(V i[[stage_in]],device const S*s[[buffer(0)]]){ return float4(s->r); }\n"
     "fragment float4 count(V i[[stage_in]],device const S*s[[buffer(0)]],device atomic_uint*n[[buffer(1)]]){"
     " atomic_fetch_add_explicit(n,1,memory_order_relaxed); return float4(s->r); }\n"
     "kernel void convert(device const uint*a[[buffer(0)]],device uint*b[[buffer(1)]],"
     " constant uint&add[[buffer(2)]],uint i[[thread_position_in_grid]]){ b[i]=a[i]+add; }\n";
enum { W = 20, CELLS = W * W, PX = 4, SIDE = W * PX };
struct S {
    uint32_t cell;
    float r;
};
int main(void) {
    @autoreleasepool {
        NSError *e = nil;
        int bad = 0;
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLLibrary> lib = [d newLibraryWithSource:src options:nil error:&e];
        if (!lib) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        id<MTLCommandQueue> q = [d newCommandQueue];
        NSArray *const names =
            @[ @[ @"one", @"plain" ], @[ @"by", @"plain" ], @[ @"at", @"late" ], @[ @"at", @"count" ] ];
        id<MTLRenderPipelineState> pipelines[4];
        for (int i = 0; i < 4; i++) {
            MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
            rd.vertexFunction = [lib newFunctionWithName:names[i][0]];
            rd.fragmentFunction = [lib newFunctionWithName:names[i][1]];
            rd.colorAttachments[0].pixelFormat = MTLPixelFormatR32Float;
            pipelines[i] = [d newRenderPipelineStateWithDescriptor:rd error:&e];
            if (!pipelines[i]) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        }
        id<MTLComputePipelineState> convert =
            [d newComputePipelineStateWithFunction:[lib newFunctionWithName:@"convert"] error:&e];
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float
                                                               width:SIDE
                                                              height:SIDE
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget;
        id<MTLTexture> target = [d newTextureWithDescriptor:td];
        id<MTLBuffer> in = [d newBufferWithLength:CELLS * 256 options:0],
                      one = [d newBufferWithLength:4096 options:MTLResourceStorageModePrivate],
                      two = [d newBufferWithLength:4096 options:MTLResourceStorageModePrivate],
                      counted = [d newBufferWithLength:4096 options:0],
                      counts = [d newBufferWithLength:CELLS * 4 options:0];
        static const char *const what[] = {"a copy, read by the vertex shader",
                                           "two copies one after the other", "indices that a kernel makes",
                                           "a copy, read by the fragment shader",
                                           "a count of the fragments, copied away between draws"};
        for (int kind = 0; kind < 5; kind++)
            for (int split = 0; split < 3;
                 split++) { /* a command buffer for all, for a cell, for each encoder */
                memset(in.contents, 0, in.length);
                memset(counted.contents, 0, counted.length);
                memset(counts.contents, 0, counts.length);
                for (uint32_t i = 0; i < CELLS; i++) {
                    if (kind == 2)
                        for (uint32_t k = 0; k < 6; k++)
                            ((uint32_t *)((char *)in.contents + i * 256))[k] =
                                i * 4 + (k < 3 ? k : 6 - k) - 7 * i;
                    else
                        *(struct S *)((char *)in.contents + i * 256) = (struct S){i, (float)i * 3 + 1};
                }
                __block id<MTLCommandBuffer> cb = [q commandBuffer];
                void (^next)(int) = ^(int finer) {
                  if (split < finer) return;
                  [cb commit];
                  cb = [q commandBuffer];
                };
                for (uint32_t i = 0; i < CELLS; i++) {
                    if (kind == 2) {
                        const uint32_t add = 7 * i;
                        id<MTLComputeCommandEncoder> x = [cb computeCommandEncoder];
                        [x setComputePipelineState:convert];
                        [x setBuffer:in offset:i * 256 atIndex:0];
                        [x setBuffer:one offset:0 atIndex:1];
                        [x setBytes:&add length:4 atIndex:2];
                        [x dispatchThreads:MTLSizeMake(6, 1, 1) threadsPerThreadgroup:MTLSizeMake(6, 1, 1)];
                        [x endEncoding];
                    } else {
                        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
                        [b copyFromBuffer:in
                                 sourceOffset:i * 256
                                     toBuffer:kind == 1 ? two : one
                            destinationOffset:0
                                         size:sizeof(struct S)];
                        if (kind == 1)
                            [b copyFromBuffer:two
                                     sourceOffset:0
                                         toBuffer:one
                                destinationOffset:0
                                             size:sizeof(struct S)];
                        [b endEncoding];
                    }
                    next(2);
                    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
                    pass.colorAttachments[0].texture = target;
                    pass.colorAttachments[0].loadAction = i ? MTLLoadActionLoad : MTLLoadActionClear;
                    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                    id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:pass];
                    [r setRenderPipelineState:pipelines[kind == 0 || kind == 1 ? 0 : kind - 1]];
                    if (kind < 2) [r setVertexBuffer:one offset:0 atIndex:0];
                    if (kind > 2) {
                        [r setVertexBytes:&i length:4 atIndex:0];
                        [r setFragmentBuffer:one offset:0 atIndex:0];
                    }
                    if (kind == 4) [r setFragmentBuffer:counted offset:0 atIndex:1];
                    if (kind == 2)
                        [r drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                                      indexCount:6
                                       indexType:MTLIndexTypeUInt32
                                     indexBuffer:one
                               indexBufferOffset:0];
                    else
                        [r drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                    [r endEncoding];
                    if (kind == 4) {
                        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
                        [b copyFromBuffer:counted
                                 sourceOffset:0
                                     toBuffer:counts
                            destinationOffset:i * 4
                                         size:4];
                        [b endEncoding];
                    }
                    next(1);
                }
                [cb commit];
                [cb waitUntilCompleted];
                static float out[SIDE][SIDE];
                [target getBytes:out
                     bytesPerRow:SIDE * 4
                      fromRegion:MTLRegionMake2D(0, 0, SIDE, SIDE)
                     mipmapLevel:0];
                unsigned wrong = 0, first = CELLS, miscounted = 0;
                for (unsigned y = 0; y < SIDE; y++)
                    for (unsigned x = 0; x < SIDE; x++) {
                        const unsigned cell = y / PX * W + x / PX;
                        if (out[y][x] == (float)cell * 3 + 1) continue;
                        if (cell < first) first = cell;
                        wrong++;
                    }
                for (unsigned i = 0; kind == 4 && i < CELLS; i++)
                    miscounted += ((uint32_t *)counts.contents)[i] != (i + 1) * PX * PX;
                if (wrong || miscounted || cb.error)
                    printf("FAIL %s, way %d: %u of %d pixels wrong, the first in cell %u, %u counts, %s\n",
                           what[kind], split, wrong, SIDE * SIDE, first, miscounted,
                           cb.error.localizedDescription.UTF8String ?: "no error"),
                        bad++;
            }
        puts(bad ? "BAD" : "all good");
        return bad != 0;
    }
}
