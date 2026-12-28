/* many: a shader with 31 textures, each of a colour of its own, in a kernel, a vertex and a fragment function; and with a gap.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

enum { TEXTURES = 31 };

int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        NSMutableString *arguments = [NSMutableString string], *sampled = [NSMutableString string],
                        *fetched = [NSMutableString string];
        for (int i = 0; i < TEXTURES; i++) {
            [arguments appendFormat:@"texture2d<float> t%d [[texture(%d)]], ", i, i];
            [sampled appendFormat:@"if (n == %d) c = t%d.sample(s, float2(0.5), level(0));\n", i, i];
            [fetched appendFormat:@"if (n == %d) c = t%d.read(uint2(1));\n", i, i];
        }
        NSString *source = [NSString
            stringWithFormat:
                @"#include <metal_stdlib>\nusing namespace metal; constexpr sampler s(filter::nearest);\n"
                 "kernel void k(%@ device float4 *out [[buffer(0)]], uint n [[thread_position_in_grid]]) { "
                 "float4 c = 0; %@ out[n] = c; }\n"
                 "struct V { float4 p [[position]]; float size [[point_size]]; float4 v [[flat]]; uint n "
                 "[[flat]]; };\n"
                 "vertex V v(%@ uint n [[vertex_id]]) { float4 c = 0; %@ return {float4((n + 0.5) / 16 - 1, "
                 "0.0, 0, 1), 1, c, n}; }\n"
                 "fragment float4 f(%@ V in [[stage_in]]) { float4 c = 0; uint n = in.n; %@ return "
                 "float4(c.rg, in.v.rg); }\n",
                arguments, sampled, arguments, fetched, arguments, sampled];
        NSError *error = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:source options:nil error:&error];
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = [l newFunctionWithName:@"v"];
        p.fragmentFunction = [l newFunctionWithName:@"f"];
        p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
        p.inputPrimitiveTopology = MTLPrimitiveTopologyClassPoint;
        id<MTLRenderPipelineState> render = [d newRenderPipelineStateWithDescriptor:p error:&error];
        id<MTLComputePipelineState> compute =
            [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"k"] error:&error];
        if (!render || !compute) {
            printf("BAD  no pipeline: %s\nNOT RIGHT\n", error.localizedDescription.UTF8String);
            return 1;
        }
        id<MTLTexture> t[TEXTURES];
        for (int i = 0; i < TEXTURES; i++) {
            const float colour[4] = {i + 1, 100 - i, 0, 1};
            float texels[16];
            for (int k = 0; k < 16; k++)
                texels[k] = colour[k % 4];
            MTLTextureDescriptor *a =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                   width:2
                                                                  height:2
                                                               mipmapped:NO];
            a.usage = MTLTextureUsageShaderRead;
            t[i] = [d newTextureWithDescriptor:a];
            [t[i] replaceRegion:MTLRegionMake2D(0, 0, 2, 2) mipmapLevel:0 withBytes:texels bytesPerRow:32];
        }
        MTLTextureDescriptor *a =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                               width:32
                                                              height:1
                                                           mipmapped:NO];
        a.usage = MTLTextureUsageRenderTarget;
        id<MTLTexture> target = [d newTextureWithDescriptor:a];
        id<MTLBuffer> out = [d newBufferWithLength:TEXTURES * 16 options:MTLResourceStorageModeShared];

        int failed = 0;
        for (int gap = 0; gap < 2;
             gap++) { /* then without texture 17: nothing is read there, and the others stay */
            id<MTLCommandBuffer> c = [q commandBuffer];
            id<MTLComputeCommandEncoder> e = [c computeCommandEncoder];
            [e setComputePipelineState:compute];
            for (int i = 0; i < TEXTURES; i++)
                [e setTexture:gap && i == 17 ? nil : t[i] atIndex:i];
            [e setBuffer:out offset:0 atIndex:0];
            [e dispatchThreads:MTLSizeMake(TEXTURES, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
            [e endEncoding];
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture = target;
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:pass];
            [r setRenderPipelineState:render];
            for (int i = 0; i < TEXTURES; i++) {
                [r setVertexTexture:gap && i == 17 ? nil : t[i] atIndex:i];
                [r setFragmentTexture:gap && i == 17 ? nil : t[i] atIndex:i];
            }
            [r drawPrimitives:MTLPrimitiveTypePoint vertexStart:0 vertexCount:TEXTURES];
            [r endEncoding];
            [c commit];
            [c waitUntilCompleted];
            float seen[32][4];
            [target getBytes:seen
                 bytesPerRow:sizeof seen
                  fromRegion:MTLRegionMake2D(0, 0, 32, 1)
                 mipmapLevel:0];
            const float *k = out.contents;
            int bad[3] = {0};
            for (int i = 0; i < TEXTURES; i++) {
                if (gap && i == 17) continue;
                bad[0] += k[i * 4] != i + 1 || k[i * 4 + 1] != 100 - i;
                bad[1] += seen[i][0] != i + 1 || seen[i][1] != 100 - i;
                bad[2] += seen[i][2] != i + 1 || seen[i][3] != 100 - i;
            }
            const char *const stage[3] = {"kernel", "fragment function", "vertex function"};
            for (int i = 0; i < 3; i++) {
                printf("%s %s with %d textures%s: %d wrong\n", bad[i] ? "BAD " : "ok  ", stage[i], TEXTURES,
                       gap ? ", one missing" : "", bad[i]);
                failed |= bad[i] != 0;
            }
        }
        puts(failed ? "NOT RIGHT" : "all good");
        return failed;
    }
}
