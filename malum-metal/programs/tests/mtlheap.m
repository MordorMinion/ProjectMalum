/* mtlheap: pictures with more geometry than the GPU keeps room for at first: every pixel has two triangles of its own.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal; struct V{float4 p[[position]]; float4 c[[flat]];};\n"
     "vertex V v(uint i[[vertex_id]],constant uint&w[[buffer(0)]]){ uint q=i/6,k=i%6; uint2 "
     "at=uint2(q%w,q/w); float2 c=float2(k==1||k==2||k==4,k==2||k==4||k==5); return "
     "{float4((float2(at)+c)/w*2-1,0,1),float4(at.x&255,at.y&255,at.x>>8,at.y>>8)/255}; }\n"
     "fragment float4 f(V i[[stage_in]]){ return i.c; }";
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        if (!d) {
            printf("FAIL no device\n");
            return 1;
        }
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = [l newFunctionWithName:@"v"];
        p.fragmentFunction = [l newFunctionWithName:@"f"];
        p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        id<MTLRenderPipelineState> s = [d newRenderPipelineStateWithDescriptor:p error:&e];
        if (!s) {
            printf("FAIL %s\n", e.description.UTF8String);
            return 1;
        }
        id<MTLCommandQueue> q = [d newCommandQueue];
        int bad = 0;
        unsigned sizes[] = {64, 256, 512, 1024, 1024, 256};
        for (int k = 0; k < 6; k++) {
            @autoreleasepool {
                unsigned w = sizes[k];
                MTLTextureDescriptor *t =
                    [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                       width:w
                                                                      height:w
                                                                   mipmapped:NO];
                t.usage = 5;
                id<MTLTexture> a = [d newTextureWithDescriptor:t];
                id<MTLCommandBuffer> c = [q commandBuffer];
                MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
                r.colorAttachments[0].texture = a;
                r.colorAttachments[0].loadAction = MTLLoadActionClear;
                r.colorAttachments[0].clearColor = MTLClearColorMake(1, 1, 1, 1);
                r.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> n = [c renderCommandEncoderWithDescriptor:r];
                [n setRenderPipelineState:s];
                [n setVertexBytes:&w length:4 atIndex:0];
                [n drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:w * w * 6];
                [n endEncoding];
                double t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
                [c commit];
                [c waitUntilCompleted];
                t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6 - t0;
                uint8_t *x = malloc(w * w * 4);
                [a getBytes:x bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, w) mipmapLevel:0];
                int wrong = 0, at = -1;
                for (unsigned y = 0; y < w; y++)
                    for (unsigned i = 0; i < w; i++) {
                        uint8_t *v = x + (y * w + i) * 4;
                        unsigned row = w - 1 - y;
                        if (v[0] != (i & 255) || v[1] != (row & 255) || v[2] != i >> 8 || v[3] != row >> 8) {
                            if (!wrong) at = y * w + i;
                            wrong++;
                        }
                    }
                bad += wrong || c.error;
                printf("%s %u triangles, %.0f ms: %d pixels wrong", wrong || c.error ? "FAIL" : "ok  ",
                       w * w * 2, t0, wrong);
                if (wrong)
                    printf(", first at %d,%d: %d %d %d %d", at % w, at / w, x[at * 4], x[at * 4 + 1],
                           x[at * 4 + 2], x[at * 4 + 3]);
                if (c.error) printf(" (%s)", c.error.localizedDescription.UTF8String);
                printf("\n");
                free(x);
            }
        }
        printf(bad ? "%d FAILED\n" : "all good\n", bad);
        return bad != 0;
    }
}
