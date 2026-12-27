/* unstored: a colour attachment that is not stored holds what its format can hold as long as the pass lasts. SwiftUI adds up in one
 * how much of a pixel a letter covers (RenderBox, RG16Float), and reads it in the same pass; with 8 bits a channel, 0 to 1, text
 * was missing.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

static NSString *const source =
    @"#include <metal_stdlib>\n"
     "using namespace metal;\n"
     "vertex float4 whole(uint i [[vertex_id]]) { return float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1); }\n"
     "struct Out { float4 shown [[color(0)]]; float2 sum [[color(1)]]; };\n"
     "fragment Out add(constant float2 &v [[buffer(0)]]) { return { float4(0), v }; }\n"
     "struct In { float2 sum [[color(1)]]; };\n"
     "struct Shown { float4 shown [[color(0)]]; };\n"
     "fragment Shown show(In in) { return { float4(in.sum.x / 8, -in.sum.y / 8, 0, 1) }; }\n";

int main(void) {
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queue = [device newCommandQueue];
        NSError *error = nil;
        id<MTLLibrary> library = [device newLibraryWithSource:source options:nil error:&error];
        const MTLPixelFormat formats[] = {MTLPixelFormatRG16Float, MTLPixelFormatRG32Float,
                                          MTLPixelFormatRGBA16Float};
        int failed = !library;
        if (!library) printf("FAIL %s\n", error.localizedDescription.UTF8String);
        for (unsigned f = 0; library && f < 3; f++) {
            for (unsigned stored = 0; stored < 2; stored++) {
                id<MTLRenderPipelineState> state[2];
                for (unsigned i = 0; i < 2; i++) {
                    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
                    d.vertexFunction = [library newFunctionWithName:@"whole"];
                    d.fragmentFunction = [library newFunctionWithName:i ? @"show" : @"add"];
                    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
                    d.colorAttachments[1].pixelFormat = formats[f];
                    d.colorAttachments[1].writeMask = i ? MTLColorWriteMaskNone : MTLColorWriteMaskAll;
                    d.colorAttachments[1].blendingEnabled = !i;
                    d.colorAttachments[1].destinationRGBBlendFactor = MTLBlendFactorOne;
                    d.colorAttachments[1].destinationAlphaBlendFactor = MTLBlendFactorOne;
                    state[i] = [device newRenderPipelineStateWithDescriptor:d error:&error];
                    if (!state[i]) {
                        printf("FAIL %s\n", error.localizedDescription.UTF8String);
                        return 1;
                    }
                }
                id<MTLTexture> target[2];
                MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
                for (unsigned i = 0; i < 2; i++) {
                    MTLTextureDescriptor *d = [MTLTextureDescriptor
                        texture2DDescriptorWithPixelFormat:i ? formats[f] : MTLPixelFormatRGBA8Unorm
                                                     width:64
                                                    height:64
                                                 mipmapped:NO];
                    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
                    target[i] = [device newTextureWithDescriptor:d];
                    pass.colorAttachments[i].texture = target[i];
                    pass.colorAttachments[i].loadAction = MTLLoadActionClear;
                    pass.colorAttachments[i].clearColor = MTLClearColorMake(0, 0, 0, 0);
                    pass.colorAttachments[i].storeAction =
                        i && !stored ? MTLStoreActionDontCare : MTLStoreActionStore;
                }
                id<MTLCommandBuffer> commands = [queue commandBuffer];
                id<MTLRenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:pass];
                const float add[2] = {2, -1};
                [encoder setRenderPipelineState:state[0]];
                [encoder setFragmentBytes:add length:sizeof add atIndex:0];
                for (unsigned i = 0; i < 2; i++)
                    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                [encoder setRenderPipelineState:state[1]];
                [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                [encoder endEncoding];
                [commands commit];
                [commands waitUntilCompleted];
                uint8_t texel[4] = {0};
                [target[0] getBytes:texel
                        bytesPerRow:4
                         fromRegion:MTLRegionMake2D(31, 17, 1, 1)
                        mipmapLevel:0];
                /* 2 + 2 and -1 - 1, an eighth of each */
                const int good = abs(texel[0] - 128) < 2 && abs(texel[1] - 64) < 2;
                failed |= !good;
                printf("%s format %lu, %s: %d and %d, should be 128 and 64\n", good ? "ok  " : "FAIL",
                       (unsigned long)formats[f], stored ? "stored" : "not stored", texel[0], texel[1]);
            }
        }
        printf("%s\n", failed ? "FAILED" : "all good");
        return failed;
    }
}
