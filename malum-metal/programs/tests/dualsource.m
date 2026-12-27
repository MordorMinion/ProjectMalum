/* dualsource: blending with a second colour of the fragment function, [[color(0), index(1)]], as Chrome and Steam draw text and soft edges, and
 * with the encoder's blend colour.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdlib.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "vertex float4 all(uint v [[vertex_id]]) { return float4(v & 1 ? 1 : -1, v & 2 ? 1 : -1, 0, 1); }\n"
     "struct Two { float4 a [[color(0), index(0)]]; float4 b [[color(0), index(1)]]; };\n"
     "fragment Two paint(constant float4 *c [[buffer(0)]]) { Two t; t.a = c[0]; t.b = c[1]; return t; }\n";
static const float one[4] = {0.8f, 0.4f, 0.2f, 0.6f}, two[4] = {0.25f, 0.5f, 0.75f, 0.4f},
                   before[4] = {0.6f, 0.2f, 1, 0.5f}, fixed[4] = {0.3f, 0.9f, 0.45f, 0.7f};
static float factor(MTLBlendFactor f, int k) {
    switch (f) {
    case MTLBlendFactorZero:
        return 0;
    case MTLBlendFactorOne:
        return 1;
    case MTLBlendFactorSource1Color:
        return two[k];
    case MTLBlendFactorOneMinusSource1Color:
        return 1 - two[k];
    case MTLBlendFactorSource1Alpha:
        return two[3];
    case MTLBlendFactorOneMinusSource1Alpha:
        return 1 - two[3];
    case MTLBlendFactorBlendColor:
        return fixed[k];
    case MTLBlendFactorOneMinusBlendColor:
        return 1 - fixed[k];
    case MTLBlendFactorBlendAlpha:
        return fixed[3];
    default:
        return 1 - fixed[3];
    }
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        id<MTLCommandQueue> q = [d newCommandQueue];
        const MTLBlendFactor use[10] = {MTLBlendFactorZero,         MTLBlendFactorOne,
                                        MTLBlendFactorSource1Color, MTLBlendFactorOneMinusSource1Color,
                                        MTLBlendFactorSource1Alpha, MTLBlendFactorOneMinusSource1Alpha,
                                        MTLBlendFactorBlendColor,   MTLBlendFactorOneMinusBlendColor,
                                        MTLBlendFactorBlendAlpha,   MTLBlendFactorOneMinusBlendAlpha};
        int bad = 0;
        for (int i = 0; i < 240; i++) {
            const MTLBlendFactor s = use[i % 10], o = use[i / 10 % 10];
            const NSUInteger samples = i < 100 || i >= 200 ? 1 : 4;
            MTLRenderPipelineDescriptor *r = [MTLRenderPipelineDescriptor new];
            r.vertexFunction = [l newFunctionWithName:@"all"];
            r.fragmentFunction = [l newFunctionWithName:@"paint"];
            r.rasterSampleCount = samples;
            MTLRenderPipelineColorAttachmentDescriptor *a = r.colorAttachments[0];
            a.pixelFormat = MTLPixelFormatRGBA8Unorm;
            a.blendingEnabled = YES;
            /* minimum and maximum are of the colours, whatever the factors */
            const MTLBlendOperation op = i < 200 ? MTLBlendOperationAdd
                                         : i % 2 ? MTLBlendOperationMax
                                                 : MTLBlendOperationMin;
            a.rgbBlendOperation = a.alphaBlendOperation = op;
            a.sourceRGBBlendFactor = a.sourceAlphaBlendFactor = s;
            a.destinationRGBBlendFactor = a.destinationAlphaBlendFactor = o;
            id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:r error:&e];
            if (!p) {
                printf("FAIL %lu, %lu: %s\n", (unsigned long)s, (unsigned long)o,
                       e.localizedDescription.UTF8String);
                bad++;
                continue;
            }
            MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:a.pixelFormat
                                                                                         width:16
                                                                                        height:16
                                                                                     mipmapped:NO];
            t.usage = MTLTextureUsageRenderTarget;
            t.storageMode = MTLStorageModeShared;
            id<MTLTexture> out = [d newTextureWithDescriptor:t], many = nil;
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
            pass.colorAttachments[0].texture = out;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            if (samples > 1) {
                t.textureType = MTLTextureType2DMultisample;
                t.sampleCount = samples;
                t.storageMode = MTLStorageModePrivate;
                many = [d newTextureWithDescriptor:t];
                pass.colorAttachments[0].texture = many;
                pass.colorAttachments[0].resolveTexture = out;
                pass.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
            }
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].clearColor =
                MTLClearColorMake(before[0], before[1], before[2], before[3]);
            id<MTLCommandBuffer> c = [q commandBuffer];
            id<MTLRenderCommandEncoder> x = [c renderCommandEncoderWithDescriptor:pass];
            float colours[8];
            memcpy(colours, one, 16);
            memcpy(colours + 4, two, 16);
            [x setRenderPipelineState:p];
            [x setFragmentBytes:colours length:32 atIndex:0];
            [x setBlendColorRed:fixed[0] green:fixed[1] blue:fixed[2] alpha:fixed[3]];
            [x drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            [x endEncoding];
            [c commit];
            [c waitUntilCompleted];
            uint8_t px[16 * 16 * 4];
            [out getBytes:px bytesPerRow:64 fromRegion:MTLRegionMake2D(0, 0, 16, 16) mipmapLevel:0];
            for (int k = 0; k < 4; k++) {
                const float sum = one[k] * factor(s, k) + before[k] * factor(o, k);
                const float want = 255 * (op == MTLBlendOperationMax   ? fmaxf(one[k], before[k])
                                          : op == MTLBlendOperationMin ? fminf(one[k], before[k])
                                                                       : fminf(1, sum));
                if (fabsf(px[4 * 119 + k] - want) > 2) {
                    printf("FAIL %lu, %lu, %lu samples: channel %d is %d, not %.0f\n", (unsigned long)s,
                           (unsigned long)o, (unsigned long)samples, k, px[4 * 119 + k], want);
                    bad++;
                }
            }
        }
        puts(bad ? "FAILED" : "all good");
        return bad != 0;
    }
}
