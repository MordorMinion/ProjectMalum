/* mtlstat: reading a texture by pixel and writing another from a compute kernel, in the forms Apple's statistics kernels use.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\nstruct P { ushort2 a, b, n, d; uint e, f; };\n"
     "kernel void fill(texture2d<float,access::write> d [[texture(0)]], ushort2 g "
     "[[thread_position_in_grid]]) { d.write(float4(g.x+1,g.y+1,3,4),g); }\n"
     "kernel void one32(texture2d<float,access::write> d [[texture(0)]], texture2d<float> s [[texture(1)]], "
     "uint g [[thread_position_in_grid]]) { d.write(s.read(uint2(0,g)),uint2(g,0)); }\n"
     "kernel void one16(texture2d<float,access::write> d [[texture(0)]], texture2d<float> s [[texture(1)]], "
     "ushort g [[thread_position_in_grid]]) { d.write(s.read(ushort2(0,g)),ushort2(g,0)); }\n"
     "kernel void konst(texture2d<float,access::write> d [[texture(0)]], ushort g "
     "[[thread_position_in_grid]]) { d.write(float4(g,1,2,3),ushort2(g,0)); }\n"
     "kernel void ubo(texture2d<float,access::write> d [[texture(0)]], constant P&p [[buffer(0)]], ushort g "
     "[[thread_position_in_grid]]) { d.write(float4(p.n.x,p.n.y,p.a.x,g),ushort2(g,0)); }\n"
     "kernel void swap(texture2d<float,access::write> d [[texture(1)]], texture2d<float> s [[texture(0)]], "
     "uint g [[thread_position_in_grid]]) { d.write(s.read(uint2(0,g)),uint2(g,0)); }\n"
     "kernel void samp(texture2d<float,access::write> d [[texture(0)]], texture2d<float> s [[texture(1)]], "
     "uint g [[thread_position_in_grid]]) { constexpr sampler m(coord::pixel,filter::nearest); "
     "d.write(s.sample(m,float2(.5,g+.5)),uint2(g,0)); }\n"
     "kernel void both(texture2d<float,access::write> d [[texture(0)]], texture2d<float> s [[texture(1)]], "
     "uint g [[thread_position_in_grid]]) { constexpr sampler m(coord::pixel,filter::nearest); "
     "d.write(float4(s.read(uint2(0,g)).xy,s.sample(m,float2(.5,g+.5)).xy),uint2(g,0)); }\n"
     "kernel void size(texture2d<float,access::write> d [[texture(0)]], texture2d<float> s [[texture(1)]], "
     "uint g [[thread_position_in_grid]]) { d.write(float4(s.get_width(),s.get_height(),0,0),uint2(g,0)); }\n"
     "kernel void loop(texture2d<float,access::write> d [[texture(0)]], texture2d<float> s [[texture(1)]], "
     "constant P&p [[buffer(0)]], ushort g [[thread_position_in_grid]]) { ushort2 c(0,g); float4 "
     "v=s.read(c); for(ushort i=1;i<p.n.x;i++){c.x++; v+=s.read(c);} d.write(v,ushort2(g,0)); }\n";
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
        int sizes[][2] = {{48, 2}, {64, 2}, {48, 48}};
        for (int z = 0; z < 3; z++)
            for (int st = 0; st < 3; st++)
                for (NSString *k in
                     @[ @"konst", @"ubo", @"one32", @"one16", @"swap", @"samp", @"both", @"size", @"loop" ]) {
                    @autoreleasepool {
                        MTLTextureDescriptor *t =
                            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                               width:32
                                                                              height:48
                                                                           mipmapped:NO];
                        t.usage = 3;
                        t.storageMode = st == 1 ? MTLStorageModePrivate : MTLStorageModeShared;
                        id<MTLTexture> s = [d newTextureWithDescriptor:t];
                        t.width = sizes[z][0];
                        t.height = sizes[z][1];
                        id<MTLTexture> o = [d newTextureWithDescriptor:t];
                        id<MTLBuffer> b = [d newBufferWithLength:4096 options:0];
                        ushort *w = (ushort *)((char *)b.contents + 256);
                        for (int i = 0; i < 12; i++)
                            w[i] = 16;
                        w[0] = 7;
                        w[4] = 16;
                        w[5] = 9;
                        id<MTLCommandBuffer> c = [q commandBuffer];
                        id<MTLComputeCommandEncoder> n = [c computeCommandEncoder];
                        if (st == 2) {
                            static float f[32 * 48 * 4];
                            for (int y = 0; y < 48; y++)
                                for (int x = 0; x < 32; x++) {
                                    float *v = f + (y * 32 + x) * 4;
                                    v[0] = x + 1;
                                    v[1] = y + 1;
                                    v[2] = 3;
                                    v[3] = 4;
                                }
                            [s replaceRegion:MTLRegionMake2D(0, 0, 32, 48)
                                 mipmapLevel:0
                                   withBytes:f
                                 bytesPerRow:32 * 16];
                        }
                        [n setComputePipelineState:
                                [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"fill"]
                                                                 error:&e]];
                        [n setTexture:st == 2 ? o : s atIndex:0];
                        [n dispatchThreadgroups:MTLSizeMake(1, 1, 1)
                            threadsPerThreadgroup:MTLSizeMake(16, 48, 1)];
                        [n dispatchThreadgroups:MTLSizeMake(2, 1, 1)
                            threadsPerThreadgroup:MTLSizeMake(16, 48, 1)];
                        id<MTLComputePipelineState> p =
                            [d newComputePipelineStateWithFunction:[l newFunctionWithName:k] error:&e];
                        if (!p) {
                            printf("FAIL %s: %s\n", k.UTF8String, e.description.UTF8String);
                            bad++;
                            continue;
                        }
                        [n setComputePipelineState:p];
                        int w1 = [k isEqual:@"swap"];
                        [n setTexture:o atIndex:w1];
                        [n setTexture:s atIndex:!w1];
                        [n setBuffer:b offset:256 atIndex:0];
                        [n dispatchThreadgroups:MTLSizeMake(1, 1, 1)
                            threadsPerThreadgroup:MTLSizeMake(MIN(48, sizes[z][0]), 1, 1)];
                        [n endEncoding];
                        [c commit];
                        [c waitUntilCompleted];
                        float r[64 * 48 * 4] = {0};
                        [o getBytes:r
                            bytesPerRow:64 * 16
                             fromRegion:MTLRegionMake2D(0, 0, sizes[z][0], sizes[z][1])
                            mipmapLevel:0];
                        int wrong = 0;
                        for (int g = 0; g < MIN(48, sizes[z][0]); g++) {
                            float x = [k isEqual:@"konst"]  ? g
                                      : [k isEqual:@"ubo"]  ? 16
                                      : [k isEqual:@"loop"] ? 136
                                      : [k isEqual:@"size"] ? 32
                                                            : 1,
                                  y = [k isEqual:@"konst"]  ? 1
                                      : [k isEqual:@"ubo"]  ? 9
                                      : [k isEqual:@"loop"] ? 16 * (g + 1)
                                      : [k isEqual:@"size"] ? 48
                                                            : g + 1;
                            wrong += r[g * 4] != x || r[g * 4 + 1] != y;
                        }
                        if (wrong)
                            printf("FAIL %-6s %dx%d storage %d: %d wrong, first %g %g %g %g, sixth %g %g %g "
                                   "%g\n",
                                   k.UTF8String, sizes[z][0], sizes[z][1], st, wrong, r[0], r[1], r[2], r[3],
                                   r[20], r[21], r[22], r[23]);
                        bad += !!wrong;
                    }
                }
        printf(bad ? "%d FAILED\n" : "all good\n", bad);
        return bad != 0;
    }
}
