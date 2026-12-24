/* planes: the two planes of a video picture or a JPEG as textures, with rows the GPU cannot step by among them.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal; kernel void rd(texture2d<float> "
    @"y[[texture(0)]],texture2d<float> c[[texture(1)]],device float4*o[[buffer(0)]],uint2 "
    @"g[[thread_position_in_grid]]){ o[g.y*256+g.x]=float4(y.read(g).x,c.read(g/2).xy,1)*255; }";
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        id<MTLComputePipelineState> p = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"rd"]
                                                                         error:&e];
        id<MTLCommandQueue> q = [d newCommandQueue];
        int bad = 0;
        int sz[][2] = {{104, 156}, {128, 64}, {104, 159}, {96, 64}, {67, 51}, {256, 144}};
        for (int k = 0; k < 6; k++) {
            int w = sz[k][0], h = sz[k][1];
            NSDictionary *pr = @{
                (id)kIOSurfaceWidth : @(w),
                (id)kIOSurfaceHeight : @(h),
                (id)kIOSurfacePixelFormat : @((uint32_t)'420f'),
                (id)kIOSurfacePlaneInfo : @[
                    @{
                        (id)kIOSurfacePlaneWidth : @(w),
                        (id)kIOSurfacePlaneHeight : @(h),
                        (id)kIOSurfacePlaneBytesPerElement : @1,
                        (id)kIOSurfacePlaneBytesPerRow : @((w + 15) & ~15),
                        (id)kIOSurfacePlaneOffset : @0,
                        (id)kIOSurfacePlaneSize : @(((w + 15) & ~15) * h)
                    },
                    @{
                        (id)kIOSurfacePlaneWidth : @((w + 1) / 2),
                        (id)kIOSurfacePlaneHeight : @((h + 1) / 2),
                        (id)kIOSurfacePlaneBytesPerElement : @2,
                        (id)kIOSurfacePlaneBytesPerRow : @(((w + 1) / 2 * 2 + 15) & ~15),
                        (id)kIOSurfacePlaneOffset : @(((w + 15) & ~15) * h),
                        (id)kIOSurfacePlaneSize : @((((w + 1) / 2 * 2 + 15) & ~15) * ((h + 1) / 2))
                    }
                ]
            };
            IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)pr);
            if (!s) {
                printf("FAIL no surface\n");
                bad++;
                continue;
            }
            for (int round = 0; round < 3; round++) {
                IOSurfaceLock(s, 0, NULL);
                uint8_t *y = IOSurfaceGetBaseAddressOfPlane(s, 0), *c = IOSurfaceGetBaseAddressOfPlane(s, 1);
                size_t ry = IOSurfaceGetBytesPerRowOfPlane(s, 0), rc = IOSurfaceGetBytesPerRowOfPlane(s, 1);
                for (int j = 0; j < h; j++)
                    for (int i = 0; i < w; i++)
                        y[j * ry + i] = i + j * 3 + round * 40;
                for (int j = 0; j < (h + 1) / 2; j++)
                    for (int i = 0; i < (w + 1) / 2; i++) {
                        c[j * rc + i * 2] = i * 2 + round;
                        c[j * rc + i * 2 + 1] = j * 2 + 9;
                    }
                IOSurfaceUnlock(s, 0, NULL);
                MTLTextureDescriptor *t =
                    [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
                                                                       width:w
                                                                      height:h
                                                                   mipmapped:NO];
                t.usage = 1;
                id<MTLTexture> ty = [d newTextureWithDescriptor:t iosurface:s plane:0];
                t.pixelFormat = MTLPixelFormatRG8Unorm;
                t.width = (w + 1) / 2;
                t.height = (h + 1) / 2;
                id<MTLTexture> tc = [d newTextureWithDescriptor:t iosurface:s plane:1];
                id<MTLBuffer> b = [d newBufferWithLength:256 * 256 * 16 options:0];
                id<MTLCommandBuffer> cb = [q commandBuffer];
                id<MTLComputeCommandEncoder> n = [cb computeCommandEncoder];
                [n setComputePipelineState:p];
                [n setTexture:ty atIndex:0];
                [n setTexture:tc atIndex:1];
                [n setBuffer:b offset:0 atIndex:0];
                [n dispatchThreads:MTLSizeMake(w, h, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
                [n endEncoding];
                [cb commit];
                [cb waitUntilCompleted];
                float *o = b.contents;
                int wy = 0, wc = 0;
                for (int j = 0; j < h; j++)
                    for (int i = 0; i < w; i++) {
                        float *v = o + (j * 256 + i) * 4;
                        wy += abs((int)(v[0] + .5) - ((i + j * 3 + round * 40) & 255)) > 0;
                        wc += abs((int)(v[1] + .5) - ((i / 2 * 2 + round) & 255)) > 0 ||
                              abs((int)(v[2] + .5) - ((j / 2 * 2 + 9) & 255)) > 0;
                    }
                int ok = ty && tc && !wy && !wc;
                bad += !ok;
                printf("%s %dx%d, rows of %zu and %zu, round %d: luma%s %d wrong, chroma%s %d wrong\n",
                       ok ? "ok  " : "FAIL", w, h, ry, rc, round, ty ? "" : " (none)", wy,
                       tc ? "" : " (none)", wc);
            }
            CFRelease(s);
        }
        printf(bad ? "%d FAILED\n" : "all good\n", bad);
        return bad != 0;
    }
}
