/* surfaces: the texture of an IOSurface made again and again, as AppKit does it for each picture of an OpenGL window. What the
 * GPU has cleared is in the surface when the command buffer is done, what the processor writes is what the next texture
 * shows, and each texture has the format it was asked for.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <time.h>
enum { SIDE = 256, SURFACES = 12 };
static id<MTLDevice> d;
static id<MTLCommandQueue> q;
static id<MTLTexture> texture(IOSurfaceRef surface, MTLPixelFormat format, MTLTextureUsage usage) {
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                                  width:SIDE
                                                                                 height:SIDE
                                                                              mipmapped:NO];
    td.usage = usage;
    return [d newTextureWithDescriptor:td iosurface:surface plane:0];
}
static uint32_t pixel(IOSurfaceRef surface, size_t x, size_t y) {
    IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL);
    const uint32_t value = *(uint32_t *)((char *)IOSurfaceGetBaseAddress(surface) +
                                         y * IOSurfaceGetBytesPerRow(surface) + x * 4);
    IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
    return value;
}
static void fill(IOSurfaceRef surface, uint32_t value) {
    IOSurfaceLock(surface, 0, NULL);
    for (size_t y = 0; y < SIDE; y++)
        for (size_t x = 0; x < SIDE; x++)
            ((uint32_t *)((char *)IOSurfaceGetBaseAddress(surface) +
                          y * IOSurfaceGetBytesPerRow(surface)))[x] = value;
    IOSurfaceUnlock(surface, 0, NULL);
}
/* Byte 0 to 3 of a pixel, from a colour that is .25, .5, .75, 1 */
static bool is_color(uint32_t value, bool bgra) {
    static const int want[2][4] = {{64, 128, 191, 255}, {191, 128, 64, 255}};
    for (int i = 0; i < 4; i++)
        if (abs((int)(value >> 8 * i & 255) - want[bgra][i]) > 1) return false;
    return true;
}
int main(void) {
    @autoreleasepool {
        d = MTLCreateSystemDefaultDevice();
        q = [d newCommandQueue];
        int bad = 0;
        IOSurfaceRef surfaces[SURFACES]; /* more than are remembered */
        for (int i = 0; i < SURFACES; i++)
            surfaces[i] = IOSurfaceCreate((CFDictionaryRef)CFBridgingRetain(@{
                (id)kIOSurfaceWidth : @(SIDE),
                (id)kIOSurfaceHeight : @(SIDE),
                (id)kIOSurfaceBytesPerElement : @4,
                (id)kIOSurfacePixelFormat : @((unsigned)'BGRA')
            }));
        id<MTLBuffer> out = [d newBufferWithLength:SIDE * SIDE * 4 options:0];
        for (int round = 0; round < 200; round++)
            @autoreleasepool {
                IOSurfaceRef surface = surfaces[round < 100 ? round / 7 % 2 : round % SURFACES];
                const bool bgra = round % 3 != 0;
                fill(surface, 0x11223344u + (uint32_t)round);
                id<MTLCommandBuffer> cb = [q commandBuffer];
                @autoreleasepool {
                    id<MTLTexture> t =
                        texture(surface, bgra ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA8Unorm,
                                MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
                    if (!t || t.pixelFormat != (bgra ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA8Unorm)) {
                        printf("FAIL round %d: no texture, or one of another format\n", round), bad++;
                        continue;
                    }
                    id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
                    [b copyFromTexture:t
                                     sourceSlice:0
                                     sourceLevel:0
                                    sourceOrigin:MTLOriginMake(0, 0, 0)
                                      sourceSize:MTLSizeMake(SIDE, SIDE, 1)
                                        toBuffer:out
                               destinationOffset:0
                          destinationBytesPerRow:SIDE * 4
                        destinationBytesPerImage:0];
                    [b endEncoding];
                }
                @autoreleasepool {
                    id<MTLTexture> t =
                        texture(surface, bgra ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA8Unorm,
                                MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
                    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
                    pass.colorAttachments[0].texture = t;
                    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
                    pass.colorAttachments[0].clearColor = MTLClearColorMake(.25, .5, .75, 1);
                    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                    [[cb renderCommandEncoderWithDescriptor:pass] endEncoding];
                }
                [cb commit];
                [cb waitUntilCompleted];
                const uint32_t *seen = out.contents, last = SIDE - 1;
                if (cb.error || seen[0] != 0x11223344u + (uint32_t)round || seen[SIDE * SIDE - 1] != seen[0])
                    printf("FAIL round %d: the GPU read %08x and %08x\n", round, seen[0],
                           seen[SIDE * SIDE - 1]),
                        bad++;
                if (!is_color(pixel(surface, 0, 0), bgra) || !is_color(pixel(surface, last, last), bgra))
                    printf("FAIL round %d: %08x and %08x are in the surface\n", round, pixel(surface, 0, 0),
                           pixel(surface, last, last)),
                        bad++;
            }
        /* drawn into through a view, which is made again each time as well */
        for (int round = 0; round < 90; round++)
            @autoreleasepool {
                IOSurfaceRef surface = surfaces[round % 2];
                const bool bgra = round / 5 % 2;
                fill(surface, 0);
                id<MTLCommandBuffer> cb = [q commandBuffer];
                @autoreleasepool {
                    id<MTLTexture> view =
                        [texture(surface, MTLPixelFormatBGRA8Unorm,
                                 MTLTextureUsageRenderTarget | MTLTextureUsagePixelFormatView)
                            newTextureViewWithPixelFormat:bgra ? MTLPixelFormatBGRA8Unorm
                                                               : MTLPixelFormatRGBA8Unorm];
                    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
                    pass.colorAttachments[0].texture = view;
                    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
                    pass.colorAttachments[0].clearColor = MTLClearColorMake(.25, .5, .75, 1);
                    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                    [[cb renderCommandEncoderWithDescriptor:pass] endEncoding];
                }
                [cb commit];
                [cb waitUntilCompleted];
                if (cb.error || !is_color(pixel(surface, 0, 0), bgra) ||
                    !is_color(pixel(surface, SIDE - 1, SIDE - 1), bgra))
                    printf("FAIL view, round %d: %08x\n", round, pixel(surface, 0, 0)), bad++;
            }
        const unsigned long before = d.currentAllocatedSize;
        const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        for (int i = 0; i < 300; i++)
            @autoreleasepool {
                if (!texture(surfaces[0], MTLPixelFormatBGRA8Unorm, MTLTextureUsageRenderTarget)) bad++;
            }
        printf("a texture of the same surface again: %.1f us\n",
               (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start) / 300e3);
        for (int i = 0; i < SURFACES; i++)
            CFRelease(surfaces[i]);
        sleep(3);
        if (d.currentAllocatedSize > before)
            printf("FAIL memory: %lu before, %lu after\n", before, (unsigned long)d.currentAllocatedSize),
                bad++;
        puts(bad ? "BAD" : "all good");
        return bad != 0;
    }
}
