/* parallel: one render pass encoded by several threads: order, clears, resolves, constants.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src = @"#include <metal_stdlib>\nusing namespace metal; vertex float4 v(uint "
                             @"i[[vertex_id]],constant float4&r[[buffer(0)]]){ "
                             @"return float4(i&1?r.z:r.x,i&2?r.w:r.y,0,1); } fragment float4 f(constant "
                             @"float4&c[[buffer(0)]]){ return c; }";
enum { SIZE = 64, THREADS = 8, DRAWS = 200 };
static id<MTLRenderPipelineState> pipeline(id<MTLDevice> d, id<MTLLibrary> l, NSUInteger samples) {
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [l newFunctionWithName:@"v"];
    p.fragmentFunction = [l newFunctionWithName:@"f"];
    p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    p.rasterSampleCount = samples;
    return [d newRenderPipelineStateWithDescriptor:p error:NULL];
}
static void rect(id<MTLRenderCommandEncoder> r, float x0, float y0, float x1, float y1, float red,
                 float green) {
    const float at[] = {x0 / SIZE * 2 - 1, 1 - y0 / SIZE * 2, x1 / SIZE * 2 - 1, 1 - y1 / SIZE * 2},
                c[] = {red, green, 0, 1};
    [r setVertexBytes:at length:16 atIndex:0];
    [r setFragmentBytes:c length:16 atIndex:0];
    [r drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        id<MTLCommandQueue> q = [d newCommandQueue];
        int bad = 0;
        for (int samples = 1; samples <= 4; samples += 3) {
            id<MTLRenderPipelineState> p = pipeline(d, l, samples);
            MTLTextureDescriptor *t =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                   width:SIZE
                                                                  height:SIZE
                                                               mipmapped:NO];
            t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            id<MTLTexture> shown = [d newTextureWithDescriptor:t], drawn = shown;
            if (samples > 1) {
                t.textureType = MTLTextureType2DMultisample;
                t.sampleCount = samples;
                t.storageMode = MTLStorageModePrivate;
                drawn = [d newTextureWithDescriptor:t];
            }
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
            rp.colorAttachments[0].texture = drawn;
            rp.colorAttachments[0].loadAction = MTLLoadActionClear;
            rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
            rp.colorAttachments[0].storeAction = samples > 1 ? MTLStoreActionUnknown : MTLStoreActionStore;
            if (samples > 1) rp.colorAttachments[0].resolveTexture = shown;
            id<MTLCommandBuffer> c = [q commandBuffer];
            id<MTLParallelRenderCommandEncoder> all = [c parallelRenderCommandEncoderWithDescriptor:rp];
            if (!all) {
                printf("FAIL no parallel encoder\n");
                return 1;
            }
            NSMutableArray *encoders = [NSMutableArray new];
            for (int i = 0; i < THREADS; i++)
                [encoders addObject:[all renderCommandEncoder]];
            /* Every thread draws its own row many times, the last time in its colour, and the middle column, which the last
             * encoder made has to win although the first ones take longest. */
            dispatch_apply(THREADS, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^(size_t i) {
              id<MTLRenderCommandEncoder> r = encoders[i];
              if (i < 4) usleep((unsigned)(4 - i) * 3000);
              [r setRenderPipelineState:p];
              for (int k = 0; k < DRAWS; k++)
                  rect(r, 0, i * 8, 24, i * 8 + 8, k == DRAWS - 1 ? (i + 1) / 8.0f : 0, k / 255.0f);
              rect(r, 32, 0, 40, SIZE, (i + 1) / 8.0f, 0);
              [r endEncoding];
            });
            if (samples > 1) [all setColorStoreAction:MTLStoreActionMultisampleResolve atIndex:0];
            [all endEncoding];
            [c commit];
            [c waitUntilCompleted];
            uint8_t px[SIZE][SIZE][4];
            [shown getBytes:px
                bytesPerRow:SIZE * 4
                 fromRegion:MTLRegionMake2D(0, 0, SIZE, SIZE)
                mipmapLevel:0];
            for (int i = 0; i < THREADS; i++) {
                const uint8_t *row = px[i * 8 + 4][10], *column = px[i * 8 + 4][36],
                              *rest = px[i * 8 + 4][56];
                const int want = (i + 1) * 255 / 8;
                if (abs(row[0] - want) > 1 || row[1] != DRAWS - 1 || row[2] || column[0] != 255 ||
                    column[1] || rest[0] || rest[2] != 255) {
                    printf("FAIL %d samples, row %d: %d %d %d for %d %d 0; column %d for 255; rest %d %d for "
                           "0 255\n",
                           samples, i, row[0], row[1], row[2], want, DRAWS - 1, column[0], rest[0], rest[2]);
                    bad++;
                }
            }
        }
        printf("%s\n", bad ? "FAIL" : "all good");
        return bad ? 1 : 0;
    }
}
