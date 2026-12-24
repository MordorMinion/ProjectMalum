/* mtlpong: textures drawn into and read again and again within one command buffer, and two threads that draw.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\nstruct V{float4 p[[position]];};\n"
     "vertex V v(uint i[[vertex_id]], constant float4&r[[buffer(0)]]){ float2 c=float2(i&1,i>>1); return "
     "{float4(mix(r.xy,r.zw,c),0,1)}; }\n"
     "fragment float4 fill(constant float4&c[[buffer(0)]]){ return c; }\n"
     "fragment float4 copy(V i[[stage_in]], texture2d<float> t[[texture(3)]], constant "
     "float4&o[[buffer(0)]]){ constexpr sampler s(coord::pixel,filter::nearest); return "
     "t.sample(s,i.p.xy-o.xy); }\n"
     "fragment float4 inc(V i[[stage_in]], texture2d<float> t[[texture(0)]]){ constexpr sampler "
     "s(coord::pixel,filter::nearest); return t.sample(s,i.p.xy)+1; }\n"
     "fragment float2 grow(V i[[stage_in]], texture2d<float> t[[texture(0)]], constant "
     "float4&o[[buffer(0)]]){ constexpr sampler s(coord::pixel,filter::nearest); float2 "
     "m=t.sample(s,i.p.xy).xy; for(int k=-1;k<2;k+=2){ m=max(m,t.sample(s,i.p.xy+float2(k*o.x,0)).xy); "
     "m=max(m,t.sample(s,i.p.xy+float2(0,k*o.x)).xy);} return m; }\n";
#define OK(c, ...)                                                                                           \
    do {                                                                                                     \
        int k_ = (c);                                                                                        \
        bad += !k_;                                                                                          \
        printf(k_ ? "ok   " : "FAIL ");                                                                      \
        printf(__VA_ARGS__);                                                                                 \
        printf("\n");                                                                                        \
    } while (0)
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
        __block int bad = 0;
        id<MTLRenderPipelineState> (^pipe)(NSString *, MTLPixelFormat) = ^(NSString *f, MTLPixelFormat x) {
          MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
          p.vertexFunction = [l newFunctionWithName:@"v"];
          p.fragmentFunction = [l newFunctionWithName:f];
          p.colorAttachments[0].pixelFormat = x;
          NSError *g = nil;
          id r = [d newRenderPipelineStateWithDescriptor:p error:&g];
          if (!r) {
              printf("FAIL pipeline %s %s\n", f.UTF8String, g.description.UTF8String);
              bad++;
          }
          return r;
        };
        id<MTLTexture> (^tex)(MTLPixelFormat, int, int, int) = ^(MTLPixelFormat f, int w, int h, int st) {
          MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f
                                                                                       width:w
                                                                                      height:h
                                                                                   mipmapped:NO];
          t.usage = 5;
          t.storageMode = st;
          return [d newTextureWithDescriptor:t];
        };
        void (^pass)(id<MTLCommandBuffer>, id<MTLTexture>, int, id, id<MTLTexture>, int, float *, float *,
                     int *) = ^(id<MTLCommandBuffer> c, id<MTLTexture> to, int load, id p,
                                id<MTLTexture> from, int slot, float *r, float *u, int *sc) {
          MTLRenderPassDescriptor *x = [MTLRenderPassDescriptor renderPassDescriptor];
          x.colorAttachments[0].texture = to;
          x.colorAttachments[0].loadAction = load;
          x.colorAttachments[0].storeAction = MTLStoreActionStore;
          id<MTLRenderCommandEncoder> n = [c renderCommandEncoderWithDescriptor:x];
          [n setRenderPipelineState:p];
          if (sc) [n setScissorRect:(MTLScissorRect){sc[0], sc[1], sc[2], sc[3]}];
          [n setVertexBytes:r length:16 atIndex:0];
          [n setFragmentBytes:u length:16 atIndex:0];
          if (from) [n setFragmentTexture:from atIndex:slot];
          [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
          [n endEncoding];
        };
        float full[] = {-1, -1, 1, 1};
        const MTLPixelFormat B = MTLPixelFormatBGRA8Unorm;
        for (int st = 0; st < 3; st += 2)
            for (int load = 0; load < 3; load++) {
                id fill = pipe(@"fill", B), copy = pipe(@"copy", B);
                id<MTLTexture> a = tex(B, 896, 467, 0), t = tex(B, 896, 64, st);
                id<MTLCommandBuffer> c = [q commandBuffer];
                float z[] = {0, 0, 0, 0};
                pass(c, a, MTLLoadActionClear, fill, nil, 0, full, z, NULL);
                for (int i = 0; i < 9; i++) {
                    float u[] = {(i + 1) / 10.f, 1 - (i + 1) / 10.f, 0, 1}, o[] = {0, i * 45 + 8, 0, 0};
                    int s1[] = {0, 0, 847, 16}, s2[] = {0, i * 45 + 8, 847, 16};
                    pass(c, t, load, fill, nil, 0, full, u, s1);
                    pass(c, t, MTLLoadActionLoad, fill, nil, 0, full, u, s1);
                    pass(c, a, MTLLoadActionLoad, copy, t, 3, full, o, s2);
                }
                [c commit];
                [c waitUntilCompleted];
                static uint32_t px[467 * 896];
                [a getBytes:px bytesPerRow:896 * 4 fromRegion:MTLRegionMake2D(0, 0, 896, 467) mipmapLevel:0];
                int wrong = 0;
                uint32_t first = 0;
                for (int i = 0; i < 9; i++) {
                    uint32_t v = px[(i * 45 + 12) * 896 + 100];
                    int R = v >> 16 & 255;
                    if (abs(R - (int)(25.5 * (i + 1))) > 2 || (v >> 24) != 255) {
                        wrong++;
                        if (!first) first = v;
                    }
                }
                OK(!wrong,
                   "nine rows over one helper texture, storage %d, load action %d: %d wrong, first %08x", st,
                   load, wrong, first);
            }
        for (int n = 1; n <= 16; n *= 2) {
            id inc = pipe(@"inc", MTLPixelFormatRGBA32Float), fill = pipe(@"fill", MTLPixelFormatRGBA32Float);
            id<MTLTexture> t[2] = {tex(MTLPixelFormatRGBA32Float, 64, 64, 0),
                                   tex(MTLPixelFormatRGBA32Float, 64, 64, 0)};
            id<MTLCommandBuffer> c = [q commandBuffer];
            float z[] = {0, 0, 0, 0};
            pass(c, t[0], MTLLoadActionDontCare, fill, nil, 0, full, z, NULL);
            for (int i = 0; i < n; i++)
                pass(c, t[(i + 1) & 1], MTLLoadActionDontCare, inc, t[i & 1], 0, full, z, NULL);
            [c commit];
            [c waitUntilCompleted];
            float r[4] = {0};
            [t[n & 1] getBytes:r bytesPerRow:16 fromRegion:MTLRegionMake2D(9, 9, 1, 1) mipmapLevel:0];
            OK(r[0] == n, "%d times back and forth: %g", n, r[0]);
        }
        {
            MTLPixelFormat F = MTLPixelFormatRG16Float;
            id grow = pipe(@"grow", F), fill = pipe(@"fill", F);
            id<MTLTexture> t[2] = {tex(F, 64, 64, 0), tex(F, 64, 64, 0)};
            id<MTLCommandBuffer> c = [q commandBuffer];
            float z[] = {0, 0, 0, 0}, one[] = {-3.5, 2, 0, 0};
            int s[] = {32, 32, 1, 1};
            pass(c, t[0], MTLLoadActionClear, fill, nil, 0, full, z, NULL);
            pass(c, t[0], MTLLoadActionLoad, fill, nil, 0, full, one, s);
            int k = 0;
            for (int step = 4; step; step /= 2, k++) {
                float o[] = {step, 0, 0, 0};
                pass(c, t[(k + 1) & 1], MTLLoadActionDontCare, grow, t[k & 1], 0, full, o, NULL);
            }
            [c commit];
            [c waitUntilCompleted];
            static __fp16 r[64 * 64 * 2];
            [t[k & 1] getBytes:r bytesPerRow:64 * 4 fromRegion:MTLRegionMake2D(0, 0, 64, 64) mipmapLevel:0];
            int n = 0;
            for (int i = 0; i < 64 * 64; i++)
                n += r[i * 2 + 1] == 2;
            OK(n == 85, "three growing steps in RG16Float: %d pixels reached of 85", n);
        }
        /* one thread draws without a pause, as WebGL does; another makes textures and small pictures */
        {
            const MTLPixelFormat F = MTLPixelFormatRGBA32Float;
            id fill = pipe(@"fill", F);
            id<MTLTexture> t = tex(F, 1024, 1024, 0);
            __block volatile int stop = 0;
            __block long drawn = 0;
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
              id<MTLCommandQueue> q2 = [d newCommandQueue];
              while (!stop) {
                  @autoreleasepool {
                      id<MTLCommandBuffer> c = [q2 commandBuffer];
                      float o[] = {1, 1, 1, 1}, r[] = {-1, -1, 1, 1};
                      for (int i = 0; i < 4; i++)
                          pass(c, t, MTLLoadActionClear, fill, nil, 0, r, o, NULL);
                      [c commit];
                      drawn++;
                  }
              }
              dispatch_semaphore_signal(done);
            });
            usleep(200000);
            double worst = 0, start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
            int n = 0;
            for (; n < 100 && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6 - start < 5000; n++) {
                @autoreleasepool {
                    double b = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
                    id x = tex(F, 16, 16, 0);
                    float o[] = {1, 1, 1, 1};
                    id<MTLCommandBuffer> c = [q commandBuffer];
                    pass(c, x, MTLLoadActionClear, fill, nil, 0, full, o, NULL);
                    [c commit];
                    [c waitUntilCompleted];
                    double w = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6 - b;
                    if (w > worst) worst = w;
                }
            }
            stop = 1;
            dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
            /* Neither thread may be locked out. How many pictures it is depends on what else the machine does. */
            OK(n >= 20 && worst < 1000,
               "%d small pictures beside a thread that draws all the time (%ld), the slowest %.1f ms", n,
               drawn, worst);
        }
        printf(bad ? "%d FAILED\n" : "all good\n", bad);
        return bad != 0;
    }
}
