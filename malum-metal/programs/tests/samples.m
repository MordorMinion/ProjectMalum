/* samples: get_sample_position says where the hardware takes its samples: edges are drawn at every 32nd of a pixel, and the share
 * of the pixel that they cover has to be that of the samples behind them.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <math.h>

enum { SIZE = 32, SAMPLES = 4, AT = 13 };

static NSString *const kSource =
    @"#include <metal_stdlib>\n"
     "using namespace metal;\n"
     "vertex float4 place(uint i [[vertex_id]], constant float4 &box [[buffer(0)]]) {\n"
     "    return float4(i & 1 ? box.z : box.x, i & 2 ? box.w : box.y, 0, 1);\n"
     "}\n"
     "fragment float4 white() { return 1; }\n"
     "fragment float4 constant_index(constant uint &n [[buffer(0)]]) { return float4(get_sample_position(n), "
     "0, 1); }\n"
     "fragment float4 own_index(uint n [[sample_id]], constant uint &want [[buffer(0)]]) {\n"
     "    return n == want ? float4(get_sample_position(n), 0, 1) : float4(0);\n"
     "}\n";

/* The middle value of pixel (AT, AT) after a box in pixels has been drawn */
static void draw(id<MTLDevice> d, id<MTLCommandQueue> q, id<MTLRenderPipelineState> p, float right,
                 float bottom, uint32_t n, float out[4]) {
    MTLTextureDescriptor *t =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                           width:SIZE
                                                          height:SIZE
                                                       mipmapped:NO];
    t.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> whole = [d newTextureWithDescriptor:t];
    t.textureType = MTLTextureType2DMultisample;
    t.sampleCount = SAMPLES;
    t.storageMode = MTLStorageModePrivate;
    MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor new];
    r.colorAttachments[0].texture = [d newTextureWithDescriptor:t];
    r.colorAttachments[0].resolveTexture = whole;
    r.colorAttachments[0].loadAction = MTLLoadActionClear;
    r.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
    id<MTLCommandBuffer> c = [q commandBuffer];
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:r];
    const float box[4] = {-1, 1, right / SIZE * 2 - 1, 1 - bottom / SIZE * 2};
    [e setRenderPipelineState:p];
    [e setVertexBytes:box length:16 atIndex:0];
    [e setFragmentBytes:&n length:4 atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
    [c commit];
    [c waitUntilCompleted];
    __fp16 px[SIZE][SIZE][4];
    [whole getBytes:px bytesPerRow:SIZE * 8 fromRegion:MTLRegionMake2D(0, 0, SIZE, SIZE) mipmapLevel:0];
    for (int i = 0; i < 4; i++)
        out[i] = px[AT][AT][i];
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        NSError *error = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:kSource options:nil error:&error];
        id<MTLRenderPipelineState> p[3];
        NSString *const name[] = {@"white", @"constant_index", @"own_index"};
        for (int i = 0; i < 3; i++) {
            MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
            pd.vertexFunction = [l newFunctionWithName:@"place"];
            pd.fragmentFunction = [l newFunctionWithName:name[i]];
            pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
            pd.rasterSampleCount = SAMPLES;
            p[i] = [d newRenderPipelineStateWithDescriptor:pd error:&error];
            if (!p[i]) {
                printf("FAIL %s: %s\n", name[i].UTF8String, error.localizedDescription.UTF8String);
                return 1;
            }
        }
        int bad = 0;
        float at[SAMPLES][4], own[4], share[4];
        for (uint32_t n = 0; n < SAMPLES; n++) {
            draw(d, q, p[1], SIZE, SIZE, n, at[n]);
            draw(d, q, p[2], SIZE, SIZE, n, own);
            printf("sample %u: %.4f %.4f\n", n, at[n][0], at[n][1]);
            /* the others are 0, so that the resolved value is a quarter */
            if (fabsf(own[0] * SAMPLES - at[n][0]) > 0.002f || fabsf(own[1] * SAMPLES - at[n][1]) > 0.002f) {
                printf("FAIL sample %u calls itself %.4f %.4f\n", n, own[0] * SAMPLES, own[1] * SAMPLES);
                bad++;
            }
        }
        /* an odd number of 32nds, so that no edge meets a sample */
        for (int axis = 0; axis < 2; axis++) {
            for (int k = 1; k < 32; k += 2) {
                const float edge = k / 32.0f;
                int behind = 0;
                for (int n = 0; n < SAMPLES; n++)
                    behind += at[n][axis] < edge;
                draw(d, q, p[0], axis == 0 ? AT + edge : SIZE, axis == 1 ? AT + edge : SIZE, 0, share);
                if (fabsf(share[0] * SAMPLES - behind) > 0.01f) {
                    printf("FAIL %c edge at %.4f covers %.2f samples, not %d\n", "xy"[axis], edge,
                           share[0] * SAMPLES, behind);
                    bad++;
                }
            }
        }
        if (!bad) printf("all good\n");
        return bad != 0;
    }
}
