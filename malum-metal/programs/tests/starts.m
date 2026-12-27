/* starts: draws that start at a vertex and at an instance of their buffers, for attributes that go on with each vertex and with each
 * instance. Chrome and Steam keep the shapes of a whole window in one buffer and draw them so.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
enum { SIZE = 32 };
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "struct In { float4 at [[attribute(0)]]; float4 box [[attribute(1)]]; float4 colour [[attribute(2)]]; "
     "};\n"
     "struct Out { float4 p [[position]]; float4 c; };\n"
     "vertex Out place(In v [[stage_in]], uint i [[instance_id]], uint first [[base_instance]], uint n "
     "[[vertex_id]], uint low [[base_vertex]]) {\n"
     "    Out o; o.p = float4(mix(v.box.xy, v.box.zw, v.at.xy), 0, 1); o.c = float4(v.colour.rg, (i - first) "
     "/ 255.0f, (n - low) < 4 ? 1 : 0); return o; }\n"
     "fragment float4 paint(Out v [[stage_in]]) { return v.c; }\n";
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        if (!l) {
            puts(e.localizedDescription.UTF8String);
            return 1;
        }
        int bad = 0;
        const int strides[3] = {32, 60, 72};
        for (int mode = 0; mode < 96; mode++) {
            const int indexed = mode & 1, vbase = mode & 2 ? 53 : 0, ibase = mode & 4 ? 7 : 0, one = mode & 8,
                      n = mode & 16 ? 1 : 2, is = strides[mode / 32], vs = 48;
            /* rubbish everywhere but in the four vertices and the instances of the draw; everything in one buffer, or in two */
            const int voff = 256, ioff = one ? 8192 : 0;
            id<MTLBuffer> vb = [d newBufferWithLength:16384 options:0],
                          ib = one ? vb : [d newBufferWithLength:16384 options:0],
                          xb = [d newBufferWithLength:64 options:0];
            for (int i = 0; i < 4096; i++) {
                ((float *)vb.contents)[i] = 9;
                ((float *)ib.contents)[i] = 9;
            }
            for (int i = 0; i < 4; i++) {
                float at[4] = {i & 1, i >> 1, 0, 0};
                memcpy((char *)vb.contents + voff + (vbase + i) * vs, at, 16);
                ((uint16_t *)xb.contents)[4 + i] = i;
            }
            for (int i = 0; i < n; i++) {
                float in[8] = {i ? 0 : -1, -1, i ? 1 : 0, 1, i ? 0 : 1, i ? 1 : 0, 0, 1};
                memcpy((char *)ib.contents + ioff + (ibase + i) * is, in, 32);
            }
            MTLVertexDescriptor *v = [MTLVertexDescriptor vertexDescriptor];
            for (int k = 0; k < 3; k++) {
                v.attributes[k].format = MTLVertexFormatFloat4;
                v.attributes[k].bufferIndex = k;
                v.layouts[k].stride = k ? is : vs;
                v.layouts[k].stepFunction =
                    k ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
            }
            MTLRenderPipelineDescriptor *r = [MTLRenderPipelineDescriptor new];
            r.vertexDescriptor = v;
            r.vertexFunction = [l newFunctionWithName:@"place"];
            r.fragmentFunction = [l newFunctionWithName:@"paint"];
            r.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
            id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:r error:&e];
            if (!p) {
                puts(e.localizedDescription.UTF8String);
                return 1;
            }
            MTLTextureDescriptor *t =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                   width:SIZE
                                                                  height:SIZE
                                                               mipmapped:NO];
            t.usage = MTLTextureUsageRenderTarget;
            t.storageMode = MTLStorageModeShared;
            id<MTLTexture> out = [d newTextureWithDescriptor:t];
            MTLRenderPassDescriptor *q = [MTLRenderPassDescriptor new];
            q.colorAttachments[0].texture = out;
            q.colorAttachments[0].loadAction = MTLLoadActionClear;
            q.colorAttachments[0].storeAction = MTLStoreActionStore;
            q.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
            id<MTLCommandBuffer> c = [[d newCommandQueue] commandBuffer];
            id<MTLRenderCommandEncoder> x = [c renderCommandEncoderWithDescriptor:q];
            [x setRenderPipelineState:p];
            [x setVertexBuffer:vb offset:voff atIndex:0];
            [x setVertexBuffer:ib offset:ioff atIndex:1];
            [x setVertexBuffer:ib offset:ioff + 16 atIndex:2];
            if (indexed)
                [x drawIndexedPrimitives:MTLPrimitiveTypeTriangleStrip
                              indexCount:4
                               indexType:MTLIndexTypeUInt16
                             indexBuffer:xb
                       indexBufferOffset:8
                           instanceCount:n
                              baseVertex:vbase
                            baseInstance:ibase];
            else
                [x drawPrimitives:MTLPrimitiveTypeTriangleStrip
                      vertexStart:vbase
                      vertexCount:4
                    instanceCount:n
                     baseInstance:ibase];
            [x endEncoding];
            [c commit];
            [c waitUntilCompleted];
            static uint32_t px[SIZE * SIZE];
            [out getBytes:px bytesPerRow:SIZE * 4 fromRegion:MTLRegionMake2D(0, 0, SIZE, SIZE) mipmapLevel:0];
            int wrong = 0;
            for (int i = 0; i < SIZE * SIZE; i++)
                wrong += px[i] != (i % SIZE < SIZE / 2 ? 0xff0000ffu : n == 2 ? 0xff01ff00u : 0);
            if (wrong)
                printf("FAIL %s, first vertex %d, first instance %d, %d instances of %d bytes, %s: %d wrong, "
                       "%08x %08x\n",
                       indexed ? "indexed" : "not indexed", vbase, ibase, n, is,
                       one ? "one buffer" : "two buffers", wrong, px[0], px[SIZE - 1]);
            bad += wrong != 0;
        }
        puts(bad ? "FAILED" : "all good");
        return bad != 0;
    }
}
