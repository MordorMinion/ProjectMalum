/* heaps: resources of heaps are right and counted, and fences exist.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>
static NSString *const src = @"#include <metal_stdlib>\nusing namespace metal; kernel void "
                             @"fill(texture2d<float,access::write> t[[texture(0)]],device "
                             @"uint*o[[buffer(0)]],constant uint&v[[buffer(1)]],uint2 "
                             @"g[[thread_position_in_grid]]){ t.write(float4(g.x+v,g.y,0,1),g); "
                             @"o[g.y*32+g.x]=g.x*g.y+v; }";
static int bad;
static void expect(BOOL ok, const char *what) {
    if (!ok) {
        printf("FAIL %s\n", what);
        bad++;
    }
}
/* Everything Metal's protocols ask of an object, those among its frameworks included: MetalPerformanceShaders uses them. */
static void expect_all(id object, const char *name) {
    Protocol *protocol = objc_getProtocol(name);
    unsigned count = 0;
    struct objc_method_description *list =
        protocol ? protocol_copyMethodDescriptionList(protocol, YES, YES, &count) : NULL;
    for (unsigned i = 0; i < count; i++)
        if (![object respondsToSelector:list[i].name]) {
            printf("FAIL %s: no -%s (%s)\n", name, sel_getName(list[i].name), list[i].types);
            bad++;
        }
    free(list);
    /* optional ones: said, because who uses them asks first or knows Apple's drivers */
    list = protocol ? protocol_copyMethodDescriptionList(protocol, NO, YES, &count) : NULL;
    for (unsigned i = 0; list && i < count; i++)
        if (![object respondsToSelector:list[i].name])
            printf("%s: optional -%s\n", name, sel_getName(list[i].name));
    free(list);
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        id<MTLComputePipelineState> p = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"fill"]
                                                                         error:&e];
        id<MTLCommandQueue> q = [d newCommandQueue];
        MTLTextureDescriptor *t =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                               width:32
                                                              height:32
                                                           mipmapped:NO];
        t.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        const MTLSizeAndAlign ts = [d heapTextureSizeAndAlignWithDescriptor:t],
                              bs = [d heapBufferSizeAndAlignWithLength:4096 options:0];
        expect(ts.size >= 32 * 32 * 16 && ts.align && ts.size % ts.align == 0, "size of a texture");
        expect(bs.size >= 4096 && bs.align && bs.size % bs.align == 0, "size of a buffer");
        MTLHeapDescriptor *hd = [MTLHeapDescriptor new];
        expect([d newHeapWithDescriptor:hd] == nil, "a heap of no size");
        hd.size = 2 * (ts.size + bs.size);
        id<MTLHeap> heap = [d newHeapWithDescriptor:hd];
        heap.label = @"two of each";
        expect(heap && heap.size == hd.size && heap.usedSize == 0 && heap.device == d &&
                   [heap.label isEqual:@"two of each"] && [heap conformsToProtocol:@protocol(MTLHeap)],
               "a heap");
        expect_all(heap, "MTLHeap");
        expect_all(heap, "MTLHeapSPI");
        id<MTLFence> fence = [d newFence];
        expect_all(fence, "MTLFence");
        expect_all(fence, "MTLFenceSPI");
        expect(fence && fence.device == d, "a fence");
        id<MTLTexture> x[2];
        id<MTLBuffer> b[2];
        for (uint32_t i = 0; i < 2; i++)
            @autoreleasepool {
                x[i] = [heap newTextureWithDescriptor:t];
                b[i] = [heap newBufferWithLength:4096 options:0];
                expect(x[i] && b[i] && x[i].heap == heap && b[i].heap == heap, "resources of the heap");
                id<MTLCommandBuffer> c = [q commandBuffer];
                id<MTLComputeCommandEncoder> n = [c computeCommandEncoder];
                [n waitForFence:fence];
                [n useHeap:heap];
                [n setComputePipelineState:p];
                [n setTexture:x[i] atIndex:0];
                [n setBuffer:b[i] offset:0 atIndex:0];
                uint32_t v = i * 100;
                [n setBytes:&v length:4 atIndex:1];
                [n dispatchThreads:MTLSizeMake(32, 32, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
                [n updateFence:fence];
                [n endEncoding];
                [c commit];
                [c waitUntilCompleted];
            }
        for (uint32_t i = 0; i < 2; i++)
            @autoreleasepool {
                float got[32 * 32 * 4];
                const uint32_t *o = b[i].contents;
                [x[i] getBytes:got
                    bytesPerRow:32 * 16
                     fromRegion:MTLRegionMake2D(0, 0, 32, 32)
                    mipmapLevel:0];
                BOOL same = YES;
                for (uint32_t j = 0; j < 1024; j++)
                    same &= got[4 * j] == j % 32 + i * 100 && got[4 * j + 1] == j / 32 &&
                            o[j] == (j % 32) * (j / 32) + i * 100;
                expect(same, "what a shader wrote to them");
            }
        expect(heap.usedSize == hd.size && [heap maxAvailableSizeWithAlignment:256] == 0, "a full heap");
        expect([heap newBufferWithLength:4096 options:0] == nil, "more than the heap has");
        @autoreleasepool {
            [b[0] makeAliasable];
            expect(b[0].isAliasable && !b[1].isAliasable && heap.usedSize == hd.size - bs.size,
                   "after makeAliasable");
        }
        b[1] = nil;
        expect(heap.usedSize == hd.size - 2 * bs.size, "after a buffer is gone");
        expect([heap newBufferWithLength:2 * 4096 options:0] != nil, "the room of both");
        hd.type = MTLHeapTypePlacement;
        id<MTLHeap> placed = [d newHeapWithDescriptor:hd];
        expect([placed newBufferWithLength:4096 options:0 offset:bs.size].heapOffset == bs.size,
               "a place in a placement heap");
        expect([placed newBufferWithLength:4096 options:0 offset:hd.size] == nil, "a place behind its end");
        printf("%s\n", bad ? "FAIL" : "all good");
        return bad ? 1 : 0;
    }
}
