/* wholes: a fragment function that returns whole numbers writes all their bits into each kind of target of whole numbers. Games
 * compress textures that way: a pixel of rg32uint is a block of BC1.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

enum { SIZE = 32 };
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "vertex float4 v(uint i[[vertex_id]]){ return float4(i==1?3.0:-1.0,i==2?3.0:-1.0,0,1); }\n"
     "static uint4 bits(uint2 p){ uint n=p.y*32+p.x; return "
     "uint4(n*2654435761u+7u,n*0x9e3779b1u^(n<<27),~n*40503u,n*n*0x01000193u); }\n"
     "struct U{ uint4 c[[color(0)]]; }; struct I{ int4 c[[color(0)]]; };\n"
     "struct S{ ushort4 c[[color(0)]]; };\n"
     "fragment S fs(float4 p[[position]]){ return S{ushort4(bits(uint2(p.xy))>>16)}; }\n"
     "fragment S fb(float4 p[[position]]){ return S{ushort4(bits(uint2(p.xy))>>24)}; }\n"
     "fragment U fu(float4 p[[position]],constant uint&shift[[buffer(0)]]){ return "
     "U{bits(uint2(p.xy))>>shift}; }\n"
     "fragment I fi(float4 p[[position]],constant uint&shift[[buffer(0)]]){ return "
     "I{as_type<int4>(bits(uint2(p.xy)))>>int(shift)}; }\n";
static uint32_t bits(unsigned x, unsigned y, unsigned c) {
    const uint32_t n = y * SIZE + x;
    return c == 0   ? n * 2654435761u + 7u
           : c == 1 ? n * 0x9e3779b1u ^ n << 27
           : c == 2 ? ~n * 40503u
                    : n * n * 0x01000193u;
}
int main(void) {
    @autoreleasepool {
        static const struct {
            const char *name;
            MTLPixelFormat format;
            unsigned bytes, channels;
            const char *function;
        } kinds[] = {
            {"r32uint", MTLPixelFormatR32Uint, 4, 1, "fu"},
            {"r32sint", MTLPixelFormatR32Sint, 4, 1, "fi"},
            {"rg32uint", MTLPixelFormatRG32Uint, 4, 2, "fu"},
            {"rg32sint", MTLPixelFormatRG32Sint, 4, 2, "fi"},
            {"rgba32uint", MTLPixelFormatRGBA32Uint, 4, 4, "fu"},
            {"rgba32sint", MTLPixelFormatRGBA32Sint, 4, 4, "fi"},
            {"rg16uint", MTLPixelFormatRG16Uint, 2, 2, "fu"},
            {"rgba16sint", MTLPixelFormatRGBA16Sint, 2, 4, "fi"},
            {"rgba16uint", MTLPixelFormatRGBA16Uint, 2, 4, "fu"},
            {"rgba8uint", MTLPixelFormatRGBA8Uint, 1, 4, "fu"},
            {"rgba8sint", MTLPixelFormatRGBA8Sint, 1, 4, "fi"},
            {"rgba16uint", MTLPixelFormatRGBA16Uint, 2, 4, "fs"},
            {"rgba8uint", MTLPixelFormatRGBA8Uint, 1, 4, "fb"},
        };
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        if (!l) {
            printf("FAIL no library: %s\n", e.localizedDescription.UTF8String);
            return 2;
        }
        int bad = 0;
        for (unsigned k = 0; k < sizeof kinds / sizeof *kinds; k++) {
            MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
            pd.vertexFunction = [l newFunctionWithName:@"v"];
            pd.fragmentFunction = [l newFunctionWithName:@(kinds[k].function)];
            pd.colorAttachments[0].pixelFormat = kinds[k].format;
            id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:pd error:&e];
            if (!p) {
                printf("FAIL no pipeline for %s: %s\n", kinds[k].name, e.localizedDescription.UTF8String);
                return 2;
            }
            MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:kinds[k].format
                                                                                         width:SIZE
                                                                                        height:SIZE
                                                                                     mipmapped:NO];
            t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            t.storageMode = MTLStorageModePrivate;
            id<MTLTexture> target = [d newTextureWithDescriptor:t];
            const unsigned pixel = kinds[k].bytes * kinds[k].channels, shift = 32 - 8 * kinds[k].bytes;
            id<MTLBuffer> out = [d newBufferWithLength:SIZE * SIZE * pixel options:0];
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
            rp.colorAttachments[0].texture = target;
            rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLCommandBuffer> c = [q commandBuffer];
            id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:rp];
            [r setRenderPipelineState:p];
            [r setFragmentBytes:&shift length:4 atIndex:0];
            [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [r endEncoding];
            id<MTLBlitCommandEncoder> b = [c blitCommandEncoder];
            [b copyFromTexture:target
                             sourceSlice:0
                             sourceLevel:0
                            sourceOrigin:MTLOriginMake(0, 0, 0)
                              sourceSize:MTLSizeMake(SIZE, SIZE, 1)
                                toBuffer:out
                       destinationOffset:0
                  destinationBytesPerRow:SIZE * pixel
                destinationBytesPerImage:0];
            [b endEncoding];
            [c commit];
            [c waitUntilCompleted];
            unsigned wrong = 0;
            for (unsigned i = 0; i < SIZE * SIZE * kinds[k].channels; i++) {
                const unsigned n = i / kinds[k].channels;
                const uint32_t want = bits(n % SIZE, n / SIZE, i % kinds[k].channels) >> shift;
                uint32_t got = 0;
                memcpy(&got, (char *)out.contents + i * kinds[k].bytes, kinds[k].bytes);
                if (got != want && wrong++ == 0)
                    printf("  %s at %u,%u channel %u: %08x, not %08x\n", kinds[k].name, n % SIZE, n / SIZE,
                           i % kinds[k].channels, got, want);
            }
            printf("%s %s: %u wrong of %u\n", wrong ? "FAIL" : "ok  ", kinds[k].name, wrong,
                   SIZE * SIZE * kinds[k].channels);
            bad += wrong != 0;
        }
        printf("%s\n", bad ? "FAIL" : "all good");
        return bad ? 1 : 0;
    }
}
