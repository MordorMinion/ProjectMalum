// Vertex, instance, base vertex and base instance numbers as ushort and as uint: Metal allows both. Each vertex function writes what
// it was given into the pixels of its own cell.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

static NSString *const kSource =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "struct V { float4 p [[position]]; uint4 seen [[flat]]; };\n"
     "float4 corner(uint i, uint cell) { return float4((cell + (i & 1)) / 4.0 - 1, (i >> 1) * 2.0 - 1, 0, "
     "1); }\n"
     "template <typename T> V make(T v, T n, T bv, T bi) {\n"
     "  V o; uint i = v; if (v == 4 || v == 5 || v == 6 || v == 7) i = v - 4; else i = 0;\n"
     "  o.p = corner(i, uint(n) - 2); o.seen = uint4(v >= 4 && v <= 7, n, bv, bi); return o; }\n"
     "vertex V small(ushort v [[vertex_id]], ushort n [[instance_id]], ushort bv [[base_vertex]], ushort bi "
     "[[base_instance]]) "
     "{ return make<ushort>(v, n, bv, bi); }\n"
     "vertex V large(uint v [[vertex_id]], uint n [[instance_id]], uint bv [[base_vertex]], uint bi "
     "[[base_instance]]) "
     "{ return make<uint>(v, n, bv, bi); }\n"
     "fragment uint4 look(V v [[stage_in]]) { return v.seen; }\n";

int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:kSource options:nil error:&e];
        if (!l) return printf("%s\n", e.description.UTF8String), 1;
        int bad = 0;
        const uint16_t list[4] = {0, 1, 2, 3};
        id<MTLBuffer> index = [d newBufferWithBytes:list length:sizeof list options:0];
        for (NSString *name in @[ @"small", @"large" ])
            for (int indexed = 0; indexed < 2; ++indexed) {
                MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
                p.vertexFunction = [l newFunctionWithName:name];
                p.fragmentFunction = [l newFunctionWithName:@"look"];
                p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Uint;
                id<MTLRenderPipelineState> s = [d newRenderPipelineStateWithDescriptor:p error:&e];
                if (!s) return printf("%s\n", e.description.UTF8String), 1;
                MTLTextureDescriptor *t =
                    [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Uint
                                                                       width:64
                                                                      height:8
                                                                   mipmapped:NO];
                t.usage = MTLTextureUsageRenderTarget;
                t.storageMode = MTLStorageModeShared;
                id<MTLTexture> out = [d newTextureWithDescriptor:t];
                MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor new];
                r.colorAttachments[0].texture = out;
                r.colorAttachments[0].loadAction = MTLLoadActionClear;
                r.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLCommandBuffer> c = [[d newCommandQueue] commandBuffer];
                id<MTLRenderCommandEncoder> n = [c renderCommandEncoderWithDescriptor:r];
                [n setRenderPipelineState:s];
                if (indexed)
                    [n drawIndexedPrimitives:MTLPrimitiveTypeTriangleStrip
                                  indexCount:4
                                   indexType:MTLIndexTypeUInt16
                                 indexBuffer:index
                           indexBufferOffset:0
                               instanceCount:5
                                  baseVertex:4
                                baseInstance:2];
                else
                    [n drawPrimitives:MTLPrimitiveTypeTriangleStrip
                          vertexStart:4
                          vertexCount:4
                        instanceCount:5
                         baseInstance:2];
                [n endEncoding];
                [c commit];
                [c waitUntilCompleted];
                uint16_t got[8][64][4];
                [out getBytes:got
                    bytesPerRow:sizeof got[0]
                     fromRegion:MTLRegionMake2D(0, 0, 64, 8)
                    mipmapLevel:0];
                for (int cell = 0; cell < 5; ++cell) {
                    const uint16_t *at = got[4][cell * 8 + 4];
                    const int right = at[0] == 1 && at[1] == cell + 2 && at[2] == 4 && at[3] == 2;
                    if (!right)
                        printf("%s %s cell %d: %u %u %u %u\n", name.UTF8String, indexed ? "indexed" : "plain",
                               cell, at[0], at[1], at[2], at[3]);
                    bad += !right;
                }
            }
        puts(bad ? "FAILED" : "all good");
        return bad != 0;
    }
}
