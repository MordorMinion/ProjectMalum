/* mtlfetch: fragment shaders that read the framebuffer ([[color(n)]]), as RenderBox's distance fields do.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\nstruct V{float4 p[[position]]; float n[[flat]];};\n"
     "vertex V v(uint i[[vertex_id]], uint n[[instance_id]]){ float2 c=float2(i&1,i>>1)*2-1; return "
     "{float4(c,0,1),float(n)}; }\n"
     "struct O1{ half4 a[[color(0)]]; };\nstruct O2{ half4 a[[color(0)]]; half2 b[[color(1)]]; };\n struct "
     "OB{ half2 b[[color(1)]]; };\n"
     "fragment O1 add0(V i[[stage_in]], half4 d[[color(0)]]){ return {d+half4(1,2,0,1)}; }\n"
     "fragment OB add1(V i[[stage_in]], half2 d[[color(1)]]){ return {d+half2(1,2)}; }\n"
     "fragment O2 add01(V i[[stage_in]], half4 a[[color(0)]], half2 b[[color(1)]]){ return "
     "{a+half4(1,2,0,1),b+half2(3,1)}; }\n"
     "fragment OB min1(V i[[stage_in]], half2 d[[color(1)]]){ half k=abs(half(i.n)-half(floor(i.p.x/8)))+2; "
     "return {half2(min(d.x,k),max(d.y,k))}; }\n"
     "fragment O1 show1(V i[[stage_in]], half2 b[[color(1)]]){ return {half4(b,7,1)}; }\n"
     "fragment OB cond1(V i[[stage_in]], half2 d[[color(1)]]){ if(int(i.n)!=int(i.p.x)/8) "
     "discard_fragment(); return {d+half2(1,i.n)}; }\n";
static NSString *const facing =
    @"#include <metal_stdlib>\nusing namespace metal;\nstruct V{float4 p[[position]];};\n"
     "vertex V v(uint i[[vertex_id]], uint n[[instance_id]]){ float2 c=float2(i&1,i>>1); if(n&1) c.x=1-c.x; "
     "float x=-1+.5*n; return {float4(x+.5*c.x,c.y*2-1,0,1)}; }\n"
     "fragment float4 f(bool b[[front_facing]]){ return float4(b?1:.25,b?-1:1,0,1); }\n"
     "fragment float4 g(bool b[[front_facing]], float4 d[[color(0)]]){ return d+(b?1:-1); }\n";
/* four quads side by side, every other one mirrored */
static int front(id<MTLDevice> d, id<MTLCommandQueue> q) {
    NSError *e = nil;
    int bad = 0;
    id<MTLLibrary> l = [d newLibraryWithSource:facing options:nil error:&e];
    for (int fetch = 0; fetch < 2; fetch++)
        for (int w = 0; w < 3; w++)
            for (int strip = 0; strip < 2; strip++) {
                MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
                p.vertexFunction = [l newFunctionWithName:@"v"];
                p.fragmentFunction = [l newFunctionWithName:fetch ? @"g" : @"f"];
                p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
                id ps = [d newRenderPipelineStateWithDescriptor:p error:&e];
                if (!ps) {
                    printf("FAIL pipeline %s\n", e.description.UTF8String);
                    return 1;
                }
                MTLTextureDescriptor *x =
                    [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                       width:64
                                                                      height:16
                                                                   mipmapped:NO];
                x.usage = 5;
                id<MTLTexture> a = [d newTextureWithDescriptor:x];
                id<MTLCommandBuffer> c = [q commandBuffer];
                MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
                r.colorAttachments[0].texture = a;
                r.colorAttachments[0].loadAction = MTLLoadActionClear;
                r.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
                r.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> n = [c renderCommandEncoderWithDescriptor:r];
                [n setRenderPipelineState:ps];
                if (w) [n setFrontFacingWinding:w == 1 ? MTLWindingClockwise : MTLWindingCounterClockwise];
                [n drawPrimitives:strip ? MTLPrimitiveTypeTriangleStrip : MTLPrimitiveTypeTriangle
                      vertexStart:0
                      vertexCount:strip ? 4 : 3
                    instanceCount:4];
                [n endEncoding];
                [c commit];
                [c waitUntilCompleted];
                float t[64 * 16 * 4];
                [a getBytes:t bytesPerRow:64 * 16 fromRegion:MTLRegionMake2D(0, 0, 64, 16) mipmapLevel:0];
                int got = 0;
                for (int i = 0; i < 4; i++)
                    got |= (t[(12 * 64 + (i & 1 ? 14 : 1) + i * 16) * 4] >= 1) << i;
                int want = w == 2 ? 5 : 10;
                bad += got != want;
                printf("%s front facing, %s, winding %s%s: %x, should be %x\n", got == want ? "ok  " : "FAIL",
                       strip ? "strip" : "triangle",
                       w == 0   ? "not set"
                       : w == 1 ? "clockwise"
                                : "counterclockwise",
                       fetch ? ", with a framebuffer read" : "", got, want);
            }
    return bad;
}
static NSString *const strips =
    @"#include <metal_stdlib>\nusing namespace metal;\nstruct V{float4 p[[position]];};\n"
     "vertex V v(uint i[[vertex_id]]){ if(i>=16) return {float4(-2,-2,0,1)}; float2 c=float2(i&1,(i>>1)&1); "
     "return {float4(-1+.5*(i>>2)+.25*c.x,c.y*2-1,0,1)}; }\n"
     "fragment float4 f(){ return 1; }\n";
/* four separate quads in one indexed strip, an index of all ones between them */
static int restart(id<MTLDevice> d, id<MTLCommandQueue> q) {
    NSError *e = nil;
    int bad = 0;
    id<MTLLibrary> l = [d newLibraryWithSource:strips options:nil error:&e];
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [l newFunctionWithName:@"v"];
    p.fragmentFunction = [l newFunctionWithName:@"f"];
    p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id ps = [d newRenderPipelineStateWithDescriptor:p error:&e];
    if (!ps) {
        printf("FAIL pipeline %s\n", e.description.UTF8String);
        return 1;
    }
    for (int wide = 0; wide < 2; wide++) {
        uint16_t s[20];
        uint32_t w[20];
        for (int i = 0; i < 19; i++) {
            int end = i % 5 == 4, v = i / 5 * 4 + i % 5;
            s[i] = end ? 0xffff : v;
            w[i] = end ? 0xffffffff : v;
        }
        id<MTLBuffer> b = [d newBufferWithBytes:wide ? (void *)w : s length:wide ? 76 : 38 options:0];
        MTLTextureDescriptor *x =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                               width:64
                                                              height:16
                                                           mipmapped:NO];
        x.usage = 5;
        id<MTLTexture> a = [d newTextureWithDescriptor:x];
        id<MTLCommandBuffer> c = [q commandBuffer];
        MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
        r.colorAttachments[0].texture = a;
        r.colorAttachments[0].loadAction = MTLLoadActionClear;
        r.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
        r.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> n = [c renderCommandEncoderWithDescriptor:r];
        [n setRenderPipelineState:ps];
        [n drawIndexedPrimitives:MTLPrimitiveTypeTriangleStrip
                      indexCount:19
                       indexType:wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                     indexBuffer:b
               indexBufferOffset:0];
        [n endEncoding];
        [c commit];
        [c waitUntilCompleted];
        static float t[64 * 16 * 4];
        [a getBytes:t bytesPerRow:64 * 16 fromRegion:MTLRegionMake2D(0, 0, 64, 16) mipmapLevel:0];
        int wrong = 0;
        for (int i = 0; i < 64 * 16; i++)
            wrong += (t[i * 4] != 0) != (i % 64 % 16 < 8);
        bad += !!wrong;
        printf("%s four strips in one draw, %d-bit indices: %d pixels wrong\n", wrong ? "FAIL" : "ok  ",
               wide ? 32 : 16, wrong);
    }
    return bad;
}
/* A fragment is in the middle of its pixel */
static int middle(id<MTLDevice> d, id<MTLCommandQueue> q) {
    NSError *e = nil;
    id<MTLLibrary> l = [d
        newLibraryWithSource:
            @"#include <metal_stdlib>\nusing namespace metal; vertex float4 v(uint i[[vertex_id]]){ return "
             "float4(i==1?3:-1,i==2?3:-1,0.25,1); } fragment float4 f(float4 p[[position]]){ return p; }"
                     options:nil
                       error:&e];
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [l newFunctionWithName:@"v"];
    p.fragmentFunction = [l newFunctionWithName:@"f"];
    p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id ps = [d newRenderPipelineStateWithDescriptor:p error:&e];
    MTLTextureDescriptor *td =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                           width:32
                                                          height:32
                                                       mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> t = [d newTextureWithDescriptor:td];
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
    rp.colorAttachments[0].texture = t;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> c = [q commandBuffer];
    id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:rp];
    if (ps)
        [r setRenderPipelineState:ps], [r drawPrimitives:MTLPrimitiveTypeTriangle
                                             vertexStart:0
                                             vertexCount:3];
    [r endEncoding];
    [c commit];
    [c waitUntilCompleted];
    static float px[32][32][4];
    [t getBytes:px bytesPerRow:sizeof(px[0]) fromRegion:MTLRegionMake2D(0, 0, 32, 32) mipmapLevel:0];
    int wrong = 0;
    for (int i = 0; i < 1024; i++) {
        const float *have = px[i / 32][i % 32];
        wrong += have[0] != i % 32 + 0.5f || have[1] != i / 32 + 0.5f || fabsf(have[2] - 0.25f) > 1e-6 ||
                 have[3] != 1;
    }
    printf("%s the position of a fragment: %d wrong, the second pixel is at %g,%g\n", wrong ? "FAIL" : "ok  ",
           wrong, px[0][1][0], px[0][1][1]);
    return wrong;
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        if (!d) {
            printf("FAIL no device\n");
            return 1;
        }
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        if (!l) {
            printf("FAIL library %s\n", e.description.UTF8String);
            return 1;
        }
        id<MTLCommandQueue> q = [d newCommandQueue];
        int bad = 0;
        MTLPixelFormat f0 = MTLPixelFormatRGBA16Float, f1 = MTLPixelFormatRG16Float;
        id<MTLRenderPipelineState> (^pipe)(NSString *, int, int) = ^(NSString *f, int m0, int m1) {
          MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
          p.vertexFunction = [l newFunctionWithName:@"v"];
          p.fragmentFunction = [l newFunctionWithName:f];
          p.colorAttachments[0].pixelFormat = f0;
          p.colorAttachments[1].pixelFormat = f1;
          p.colorAttachments[0].writeMask = m0;
          p.colorAttachments[1].writeMask = m1;
          NSError *g = nil;
          id r = [d newRenderPipelineStateWithDescriptor:p error:&g];
          if (!r) printf("FAIL pipeline %s %s\n", f.UTF8String, g.description.UTF8String);
          return r;
        };
        struct {
            NSString *k;
            int show;
            float r, g;
        } t[] = {{@"add0", 0, 12, 24},  {@"add1", 1, 12, 24}, {@"add01", 0, 12, 24},
                 {@"add01", 1, 36, 12}, {@"min1", 1, 2, 0},   {@"cond1", 1, 1, 0}};
        for (int mode = 0; mode < 3; mode++)
            for (int i = 0; i < 6; i++) {
                @autoreleasepool {
                    MTLTextureDescriptor *x = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f0
                                                                                                 width:96
                                                                                                height:32
                                                                                             mipmapped:NO];
                    x.usage = 5;
                    id<MTLTexture> a = [d newTextureWithDescriptor:x];
                    x.pixelFormat = f1;
                    if (mode == 1) {
                        x.storageMode = MTLStorageModeMemoryless;
                        x.usage = 4;
                    }
                    id<MTLTexture> b = [d newTextureWithDescriptor:x];
                    if (!b) {
                        printf("FAIL no texture for the second attachment, mode %d\n", mode);
                        bad++;
                        continue;
                    }
                    id<MTLCommandBuffer> c = [q commandBuffer];
                    MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
                    r.colorAttachments[0].texture = a;
                    r.colorAttachments[0].loadAction = MTLLoadActionClear;
                    r.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
                    r.colorAttachments[0].storeAction = MTLStoreActionStore;
                    r.colorAttachments[1].texture = b;
                    r.colorAttachments[1].loadAction = MTLLoadActionClear;
                    int mn = [t[i].k isEqual:@"min1"];
                    r.colorAttachments[1].clearColor = MTLClearColorMake(mn ? 100 : 0, 0, 0, 0);
                    r.colorAttachments[1].storeAction =
                        mode == 1 ? MTLStoreActionDontCare : MTLStoreActionStore;
                    id<MTLRenderCommandEncoder> n = [c renderCommandEncoderWithDescriptor:r];
                    if (mode == 2) [n setScissorRect:(MTLScissorRect){3, 3, 90, 26}];
                    [n setRenderPipelineState:pipe(t[i].k, [t[i].k hasPrefix:@"add0"] ? 15 : 0,
                                                   [t[i].k isEqual:@"add0"] ? 0 : 15)];
                    [n drawPrimitives:MTLPrimitiveTypeTriangleStrip
                          vertexStart:0
                          vertexCount:4
                        instanceCount:12];
                    if (t[i].show) {
                        [n setRenderPipelineState:pipe(@"show1", 15, 0)];
                        [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                    }
                    [n endEncoding];
                    [c commit];
                    [c waitUntilCompleted];
                    static __fp16 p[96 * 32 * 4];
                    [a getBytes:p bytesPerRow:96 * 8 fromRegion:MTLRegionMake2D(0, 0, 96, 32) mipmapLevel:0];
                    int wrong = 0, wx = 0;
                    for (int y = 4; y < 28; y++)
                        for (int xx = 4; xx < 92; xx++) {
                            __fp16 *v = p + (y * 96 + xx) * 4;
                            float g = t[i].g;
                            int col = xx / 8;
                            if (mn) g = 2 + (col > 11 - col ? col : 11 - col);
                            if ([t[i].k isEqual:@"cond1"]) g = col;
                            if (v[0] != t[i].r || v[1] != g) {
                                if (!wrong) wx = y * 96 + xx;
                                wrong++;
                            }
                        }
                    bad += !!wrong;
                    printf("%s %-5s %s, %s: %d wrong", wrong ? "FAIL" : "ok  ", t[i].k.UTF8String,
                           t[i].show ? "seen through the second target" : "first target",
                           mode == 0   ? "stored"
                           : mode == 1 ? "memoryless"
                                       : "scissor",
                           wrong);
                    if (wrong)
                        printf("; at %d,%d %g %g %g %g", wx % 96, wx / 96, p[wx * 4], p[wx * 4 + 1],
                               p[wx * 4 + 2], p[wx * 4 + 3]);
                    printf("\n");
                }
            }
        bad += front(d, q);
        bad += restart(d, q);
        bad += middle(d, q);
        printf(bad ? "%d FAILED\n" : "all good\n", bad);
        return bad != 0;
    }
}
