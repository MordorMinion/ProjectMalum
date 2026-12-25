/* views: textures that show some levels or slices of another one, as another type, in another format or with other channels.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     /* one level out of the one before */
     "kernel void half_size(texture2d<float> from[[texture(0)]],texture2d<float,access::write> "
     "to[[texture(1)]],uint2 g[[thread_position_in_grid]]){ "
     "float4 c=0; for(uint i=0;i<4;i++) c+=from.read(g*2+uint2(i&1,i>>1)); to.write(c/4,g); }\n"
     "kernel void flat(texture2d<float> t[[texture(0)]],device float4*o[[buffer(0)]],uint2 "
     "g[[thread_position_in_grid]]){ o[g.y*8+g.x]=t.read(g); }\n"
     "kernel void bits(texture2d<uint> t[[texture(0)]],device float4*o[[buffer(0)]],uint2 "
     "g[[thread_position_in_grid]]){ uint v=t.read(g).x; "
     "o[g.y*8+g.x]=float4(v&255,v>>8&255,v>>16&255,v>>24)/255; }\n"
     "kernel void slices(texture2d_array<float> t[[texture(0)]],device float4*o[[buffer(0)]],uint2 "
     "g[[thread_position_in_grid]]){ "
     "o[g.y*8+g.x]=float4(t.read(uint2(0),g.x).xyz,t.get_array_size()); }\n"
     "kernel void sides(texturecube<float> t[[texture(0)]],device float4*o[[buffer(0)]],uint2 "
     "g[[thread_position_in_grid]]){ "
     "constexpr sampler s; const float3 "
     "to[6]={float3(1,0,0),float3(-1,0,0),float3(0,1,0),float3(0,-1,0),float3(0,0,1),float3(0,0,-1)}; "
     "o[g.y*8+g.x]=t.sample(s,to[g.x%6],level(0)); }\n"
     "vertex float4 v(uint i[[vertex_id]]){ return float4(i==1?3:-1,i==2?3:-1,0,1); } fragment float4 f(){ "
     "return float4(0.25,0.5,0.75,1); }";
static int bad;
static id<MTLDevice> d;
static id<MTLCommandQueue> q;
static id<MTLLibrary> lib;
static id<MTLBuffer> out;
static void run(NSString *kernel, NSArray<id<MTLTexture>> *textures, int width, int height) {
    NSError *e = nil;
    id<MTLComputePipelineState> p = [d newComputePipelineStateWithFunction:[lib newFunctionWithName:kernel]
                                                                     error:&e];
    id<MTLCommandBuffer> c = [q commandBuffer];
    id<MTLComputeCommandEncoder> x = [c computeCommandEncoder];
    if (!p) printf("FAIL %s: %s\n", kernel.UTF8String, e.localizedDescription.UTF8String), bad++;
    memset(out.contents, 0xaa, out.length);
    if (p) {
        [x setComputePipelineState:p];
        for (NSUInteger i = 0; i < textures.count; i++)
            [x setTexture:textures[i] atIndex:i];
        [x setBuffer:out offset:0 atIndex:0];
        [x dispatchThreads:MTLSizeMake(width, height, 1) threadsPerThreadgroup:MTLSizeMake(8, 1, 1)];
    }
    [x endEncoding];
    [c commit];
    [c waitUntilCompleted];
}
static void say(BOOL ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    bad += !ok;
}
/* What a kernel has put at (x, 0): the colour of texel(level, slice), or what is given */
static BOOL is(int x, float r, float g, float b, float a) {
    const float *h = (float *)out.contents + 4 * x;
    const BOOL ok = fabsf(h[0] - r) < 0.003f && fabsf(h[1] - g) < 0.003f && fabsf(h[2] - b) < 0.003f &&
                    fabsf(h[3] - a) < 0.003f;
    if (!ok) printf("     %d: %g %g %g %g, not %g %g %g %g\n", x, h[0], h[1], h[2], h[3], r, g, b, a);
    return ok;
}
static void colour(int level, int slice, uint8_t c[4]) {
    memcpy(c, (uint8_t[]){20 * slice + 10, 60 * level + 30, 200 - 10 * slice, 128}, 4);
}
static id<MTLTexture> made(MTLTextureType type, int slices, int levels) {
    MTLTextureDescriptor *td = [MTLTextureDescriptor new];
    td.textureType = type;
    td.pixelFormat = MTLPixelFormatRGBA8Unorm;
    td.width = td.height = 32;
    td.arrayLength = type == MTLTextureTypeCube ? 1 : slices;
    td.mipmapLevelCount = levels;
    td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget |
               MTLTextureUsagePixelFormatView;
    id<MTLTexture> t = [d newTextureWithDescriptor:td];
    for (int l = 0; l < levels; l++)
        for (int s = 0; s < slices; s++) {
            uint8_t px[1024][4];
            for (int i = 0; i < 1024; i++)
                colour(l, s, px[i]);
            [t replaceRegion:MTLRegionMake2D(0, 0, 32 >> l, 32 >> l)
                  mipmapLevel:l
                        slice:s
                    withBytes:px
                  bytesPerRow:(32 >> l) * 4
                bytesPerImage:0];
        }
    return t;
}
static id<MTLTexture> view(id<MTLTexture> t, MTLTextureType type, int level, int levels, int slice,
                           int slices) {
    return [t newTextureViewWithPixelFormat:t.pixelFormat
                                textureType:type
                                     levels:NSMakeRange(level, levels)
                                     slices:NSMakeRange(slice, slices)];
}
#define C(l, s) (20 * (s) + 10) / 255.f, (60 * (l) + 30) / 255.f, (200 - 10 * (s)) / 255.f
int main(void) {
    @autoreleasepool {
        d = MTLCreateSystemDefaultDevice();
        q = [d newCommandQueue];
        NSError *e = nil;
        lib = [d newLibraryWithSource:src options:nil error:&e];
        if (!lib) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        out = [d newBufferWithLength:64 * 16 options:0];

        /* levels made one after the other by a kernel that sees one level at a time */
        id<MTLTexture> t = made(MTLTextureType2D, 1, 4);
        uint8_t px[1024][4];
        for (int i = 0; i < 1024; i++)
            memcpy(px[i], (uint8_t[]){i % 32 * 8, i / 32 * 8, 100, 255}, 4);
        [t replaceRegion:MTLRegionMake2D(0, 0, 32, 32) mipmapLevel:0 withBytes:px bytesPerRow:128];
        for (int l = 1; l < 4; l++)
            run(@"half_size",
                @[ view(t, MTLTextureType2D, l - 1, 1, 0, 1), view(t, MTLTextureType2D, l, 1, 0, 1) ],
                32 >> l, 32 >> l);
        BOOL ok = YES;
        for (int l = 0; l < 4; l++) {
            const int n = 32 >> l;
            [t getBytes:px bytesPerRow:n * 4 fromRegion:MTLRegionMake2D(0, 0, n, n) mipmapLevel:l];
            for (int i = 0; i < n * n; i++) {
                const float middle = ((1 << l) - 1) * 4.f;
                ok = ok && fabsf(px[i][0] - ((i % n) * (8 << l) + middle)) <= 1.5f &&
                     fabsf(px[i][1] - ((i / n) * (8 << l) + middle)) <= 1.5f && px[i][2] == 100;
            }
        }
        say(ok, "levels made by a kernel, each out of a view of the one before");

        id<MTLTexture> array = made(MTLTextureType2DArray, 8, 3), cube = made(MTLTextureTypeCube, 6, 2);
        id<MTLTexture> one = view(array, MTLTextureType2D, 1, 2, 5, 1);
        run(@"flat", @[ one ], 1, 1);
        say(is(0, C(1, 5), 128 / 255.f) && one.width == 16 && one.mipmapLevelCount == 2 &&
                one.parentTexture == array && one.parentRelativeLevel == 1 && one.parentRelativeSlice == 5,
            "a slice of an array from its second level on");
        run(@"flat", @[ view(one, MTLTextureType2D, 1, 1, 0, 1) ], 1, 1);
        say(is(0, C(2, 5), 128 / 255.f), "a view of that view");
        run(@"slices", @[ view(array, MTLTextureType2DArray, 0, 3, 2, 4) ], 4, 1);
        say(is(0, C(0, 2), 4) & is(1, C(0, 3), 4) & is(3, C(0, 5), 4), "some slices as an array");
        run(@"flat", @[ view(cube, MTLTextureType2D, 1, 1, 4, 1) ], 1, 1);
        say(is(0, C(1, 4), 128 / 255.f), "a side of a cube");
        run(@"slices", @[ view(cube, MTLTextureType2DArray, 0, 1, 0, 6) ], 6, 1);
        say(is(0, C(0, 0), 6) & is(5, C(0, 5), 6), "a cube as an array");
        run(@"sides", @[ view(array, MTLTextureTypeCube, 1, 1, 2, 6) ], 6, 1);
        say(is(0, C(1, 2), 128 / 255.f) & is(1, C(1, 3), 128 / 255.f) & is(5, C(1, 7), 128 / 255.f),
            "six slices of an array as a cube");

        run(@"bits", @[ [array newTextureViewWithPixelFormat:MTLPixelFormatR32Uint
                                                 textureType:MTLTextureType2D
                                                      levels:NSMakeRange(0, 1)
                                                      slices:NSMakeRange(3, 1)] ],
            1, 1);
        say(is(0, C(0, 3), 128 / 255.f), "a slice in another format");
        const MTLTextureSwizzleChannels mixed = MTLTextureSwizzleChannelsMake(
            MTLTextureSwizzleBlue, MTLTextureSwizzleRed, MTLTextureSwizzleOne, MTLTextureSwizzleZero);
        id<MTLTexture> turned = [array newTextureViewWithPixelFormat:array.pixelFormat
                                                         textureType:MTLTextureType2D
                                                              levels:NSMakeRange(0, 1)
                                                              slices:NSMakeRange(1, 1)
                                                             swizzle:mixed];
        run(@"flat", @[ turned ], 1, 1);
        say(is(0, 190 / 255.f, 30 / 255.f, 1, 0), "channels in another order, and ones and zeros");
        const MTLTextureSwizzleChannels again = MTLTextureSwizzleChannelsMake(
            MTLTextureSwizzleGreen, MTLTextureSwizzleRed, MTLTextureSwizzleAlpha, MTLTextureSwizzleBlue);
        run(@"flat", @[ [turned newTextureViewWithPixelFormat:array.pixelFormat
                                                  textureType:MTLTextureType2D
                                                       levels:NSMakeRange(0, 1)
                                                       slices:NSMakeRange(0, 1)
                                                      swizzle:again] ],
            1, 1);
        say(is(0, 30 / 255.f, 190 / 255.f, 0, 1), "and of those once more");
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
                                                               width:8
                                                              height:8
                                                           mipmapped:NO];
        td.swizzle = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleOne, MTLTextureSwizzleOne,
                                                   MTLTextureSwizzleOne, MTLTextureSwizzleRed);
        id<MTLTexture> grey = [d newTextureWithDescriptor:td];
        uint8_t level[64];
        memset(level, 51, sizeof(level));
        [grey replaceRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0 withBytes:level bytesPerRow:8];
        run(@"flat", @[ grey ], 1, 1);
        say(is(0, 1, 1, 1, 0.2f), "a texture of one channel that is its alpha");

        /* drawn into, copied into and read through views, with everything beside them as it was */
        id<MTLTexture> target = view(array, MTLTextureType2D, 1, 1, 2, 1),
                       copied = view(array, MTLTextureType2DArray, 0, 2, 6, 2);
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
        rd.vertexFunction = [lib newFunctionWithName:@"v"];
        rd.fragmentFunction = [lib newFunctionWithName:@"f"];
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
        rp.colorAttachments[0].texture = target;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLCommandBuffer> c = [q commandBuffer];
        id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:rp];
        [r setRenderPipelineState:[d newRenderPipelineStateWithDescriptor:rd error:&e]];
        [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [r endEncoding];
        id<MTLBlitCommandEncoder> b = [c blitCommandEncoder];
        [b copyFromTexture:target
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(16, 16, 1)
                    toTexture:copied
             destinationSlice:1
             destinationLevel:1
            destinationOrigin:MTLOriginMake(0, 0, 0)];
        [b endEncoding];
        [c commit];
        [c waitUntilCompleted];
        ok = YES;
        for (int l = 0; l < 3; l++)
            for (int s = 0; s < 8; s++) {
                uint8_t want[4];
                colour(l, s, want);
                if (l == 1 && (s == 2 || s == 7)) memcpy(want, (uint8_t[]){64, 128, 191, 255}, 4);
                memset(px, 0, sizeof(px));
                [array getBytes:px
                      bytesPerRow:(32 >> l) * 4
                    bytesPerImage:0
                       fromRegion:MTLRegionMake2D(0, 0, 32 >> l, 32 >> l)
                      mipmapLevel:l
                            slice:s];
                for (int k = 0; k < 4; k++)
                    if (abs(px[5][k] - want[k]) > 1) {
                        printf("     level %d slice %d channel %d: %d, not %d\n", l, s, k, px[5][k], want[k]);
                        ok = NO;
                        break;
                    }
            }
        [copied getBytes:px
              bytesPerRow:64
            bytesPerImage:0
               fromRegion:MTLRegionMake2D(0, 0, 16, 16)
              mipmapLevel:1
                    slice:1];
        say(ok && abs(px[0][0] - 64) <= 1 && abs(px[0][2] - 191) <= 1,
            "drawing into views, copying between them, reading through them");
        say(view(array, MTLTextureType2D, 0, 1, 8, 1) == nil &&
                view(array, MTLTextureTypeCube, 0, 1, 0, 4) == nil &&
                view(array, MTLTextureType3D, 0, 1, 0, 1) == nil,
            "no view of what is not there");
    }
    printf(bad ? "%d BAD\n" : "all good\n", bad);
    return bad != 0;
}
