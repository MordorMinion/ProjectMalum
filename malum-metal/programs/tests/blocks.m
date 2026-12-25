/* blocks: compressed textures (BC, EAC, ETC2, ASTC) read by a shader, against other decoders' texels.
 *
 * SPDX-License-Identifier: MIT
 *
 * Usage: blocks REFERENCE, a file blocks_reference.py wrote. Every format is filled in four ways (whole levels, a few
 * blocks at a time, from a buffer, from another texture), every level is read by a compute shader, and the blocks are
 * read back by the processor and into a buffer. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal; kernel void rd(texture2d<float> t[[texture(0)]],device "
    @"float4*o[[buffer(0)]],constant uint2&p[[buffer(1)]],uint2 g[[thread_position_in_grid]]){ "
    @"o[g.y*p.y+g.x]=t.read(g,p.x); } kernel void rs(texture2d<float> t[[texture(0)]],sampler "
    @"s[[sampler(0)]],device "
    @"float4*o[[buffer(0)]],constant uint2&p[[buffer(1)]],uint2 g[[thread_position_in_grid]]){ "
    @"o[g.y*p.y+g.x]=p.x>99?t.sample(s,float2(g)):t.read(g,p.x); }";
struct head {
    uint32_t format, width, height, levels, blockWidth, blockHeight, srgb;
    float off;
};
static const char *const ways[] = {"whole levels", "in pieces", "from a buffer", "from a texture"};
static float linear(float s) {
    return s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f);
}
static NSUInteger least(NSUInteger size, unsigned level) {
    return MAX(size >> level, 1);
}
int main(int argc, char **argv) {
    @autoreleasepool {
        NSData *file = argc > 1 ? [NSData dataWithContentsOfFile:@(argv[1])] : nil;
        const uint8_t *at = file.bytes;
        if (!at || file.length < 8 || *(const uint32_t *)at != 0x4B4C4231) {
            printf("FAIL no reference\n");
            return 2;
        }
        uint32_t count = ((const uint32_t *)at)[1];
        at += 8;
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        id<MTLFunction> f = [l newFunctionWithName:@"rd"];
        id<MTLComputePipelineState> p = f ? [d newComputePipelineStateWithFunction:f error:&e] : nil;
        id<MTLCommandQueue> q = [d newCommandQueue];
        /* the same read beside a sampler that allows only the first level, which a read has nothing to do with */
        id<MTLFunction> fs = [l newFunctionWithName:@"rs"];
        id<MTLComputePipelineState> ps = fs ? [d newComputePipelineStateWithFunction:fs error:&e] : nil;
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.lodMaxClamp = 0;
        id<MTLSamplerState> tight = [d newSamplerStateWithDescriptor:sd];
        if (!p || !ps) {
            printf("FAIL no pipeline: %s\n", e.localizedDescription.UTF8String);
            return 2;
        }
        int bad = 0, good = 0, missing = 0;
        printf("BC %s\n", d.supportsBCTextureCompression ? "supported" : "not supported");
        for (uint32_t k = 0; k < count; k++) {
            struct head h;
            memcpy(&h, at, sizeof h);
            at += sizeof h;
            const uint8_t *data[16];
            const float *texels[16];
            uint32_t bytes[16];
            for (unsigned i = 0; i < h.levels; i++) {
                memcpy(&bytes[i], at, 4);
                data[i] = at + 4;
                texels[i] = (const float *)(at + 4 + bytes[i]);
                at += 4 + bytes[i] + least(h.width, i) * least(h.height, i) * 16;
            }
            MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:h.format
                                                                                         width:h.width
                                                                                        height:h.height
                                                                                     mipmapped:NO];
            t.mipmapLevelCount = h.levels;
            t.usage = MTLTextureUsageShaderRead;
            id<MTLTexture> made[4] = {nil};
            int wrong = 0;
            for (int way = 0; way < 4; way++) {
                id<MTLTexture> x = made[way] = [d newTextureWithDescriptor:t];
                if (!x) {
                    missing++;
                    printf("FAIL format %u: no texture\n", h.format);
                    wrong = -1;
                    break;
                }
                id<MTLCommandBuffer> c = [q commandBuffer];
                id<MTLBlitCommandEncoder> b = way >= 2 ? [c blitCommandEncoder] : nil;
                for (unsigned i = 0; i < h.levels; i++) {
                    NSUInteger w = least(h.width, i), hh = least(h.height, i);
                    NSUInteger across = (w + h.blockWidth - 1) / h.blockWidth,
                               down = (hh + h.blockHeight - 1) / h.blockHeight;
                    NSUInteger row = bytes[i] / down, one = row / across;
                    if (way == 0) {
                        [x replaceRegion:MTLRegionMake2D(0, 0, w, hh)
                             mipmapLevel:i
                               withBytes:data[i]
                             bytesPerRow:row];
                    } else if (way == 1) {
                        for (NSUInteger v = 0; v < down; v += 2)
                            for (NSUInteger u = 0; u < across; u += 3) {
                                /* odd levels: texels up to the edge; even ones: whole blocks beyond it */
                                NSUInteger rw = MIN(3, across - u) * h.blockWidth,
                                           rh = MIN(2, down - v) * h.blockHeight;
                                if (i & 1) {
                                    rw = MIN(rw, w - u * h.blockWidth);
                                    rh = MIN(rh, hh - v * h.blockHeight);
                                }
                                [x replaceRegion:MTLRegionMake2D(u * h.blockWidth, v * h.blockHeight, rw, rh)
                                     mipmapLevel:i
                                       withBytes:data[i] + v * row + u * one
                                     bytesPerRow:row];
                            }
                    } else if (way == 2) {
                        id<MTLBuffer> from = [d newBufferWithLength:bytes[i] + 256 options:0];
                        memcpy((uint8_t *)from.contents + 256, data[i], bytes[i]);
                        [b copyFromBuffer:from
                                   sourceOffset:256
                              sourceBytesPerRow:row
                            sourceBytesPerImage:bytes[i]
                                     sourceSize:MTLSizeMake(w, hh, 1)
                                      toTexture:x
                               destinationSlice:0
                               destinationLevel:i
                              destinationOrigin:MTLOriginMake(0, 0, 0)];
                    } else {
                        [b copyFromTexture:made[0]
                                  sourceSlice:0
                                  sourceLevel:i
                                 sourceOrigin:MTLOriginMake(0, 0, 0)
                                   sourceSize:MTLSizeMake(w, hh, 1)
                                    toTexture:x
                             destinationSlice:0
                             destinationLevel:i
                            destinationOrigin:MTLOriginMake(0, 0, 0)];
                    }
                }
                [b endEncoding];
                id<MTLBuffer> got[16], back[16];
                for (unsigned i = 0; i < h.levels; i++) {
                    NSUInteger w = least(h.width, i), hh = least(h.height, i),
                               down = (hh + h.blockHeight - 1) / h.blockHeight;
                    uint32_t say[2] = {i, (uint32_t)w};
                    got[i] = [d newBufferWithLength:w * hh * 16 options:0];
                    back[i] = [d newBufferWithLength:bytes[i] options:0];
                    id<MTLComputeCommandEncoder> n = [c computeCommandEncoder];
                    [n setComputePipelineState:way == 1 ? ps : p];
                    if (way == 1) [n setSamplerState:tight atIndex:0];
                    [n setTexture:x atIndex:0];
                    [n setBuffer:got[i] offset:0 atIndex:0];
                    [n setBytes:say length:sizeof say atIndex:1];
                    [n dispatchThreads:MTLSizeMake(w, hh, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
                    [n endEncoding];
                    id<MTLBlitCommandEncoder> o = [c blitCommandEncoder];
                    [o copyFromTexture:x
                                     sourceSlice:0
                                     sourceLevel:i
                                    sourceOrigin:MTLOriginMake(0, 0, 0)
                                      sourceSize:MTLSizeMake(w, hh, 1)
                                        toBuffer:back[i]
                               destinationOffset:0
                          destinationBytesPerRow:bytes[i] / down
                        destinationBytesPerImage:bytes[i]];
                    [o endEncoding];
                }
                [c commit];
                [c waitUntilCompleted];
                unsigned shader = 0, readBack = 0, copied = 0, said = 0;
                char first[200] = "";
                for (unsigned i = 0; i < h.levels; i++) {
                    NSUInteger w = least(h.width, i), hh = least(h.height, i),
                               down = (hh + h.blockHeight - 1) / h.blockHeight;
                    const float *o = got[i].contents;
                    float worst = 0;
                    NSUInteger where = 0, over = 0;
                    for (NSUInteger j = 0; j < w * hh * 4; j++) {
                        float g = o[j], r = texels[i][j];
                        float allowed = h.off;
                        if (h.srgb && j % 4 != 3) {
                            /* the same distance in the stored value, wherever on the curve it is */
                            allowed = MAX(linear(MIN(r + h.off, 1)) - linear(r),
                                          linear(r) - linear(MAX(r - h.off, 0)));
                            r = linear(r);
                        }
                        float miss = fabsf(g - r);
                        if (!(miss <= allowed + 1e-5f)) {
                            over++;
                            if (!(miss <= worst)) {
                                worst = miss;
                                where = j;
                            }
                        }
                    }
                    if (over) {
                        shader |= 1u << i;
                        if (!said++)
                            snprintf(first, sizeof first,
                                     "level %u: %lu of %lu values, most at %lu,%lu channel %lu: %g for %g", i,
                                     (unsigned long)over, (unsigned long)(w * hh * 4),
                                     (unsigned long)(where / 4 % w), (unsigned long)(where / 4 / w),
                                     (unsigned long)(where % 4), o[where], texels[i][where]);
                    }
                    NSMutableData *read = [NSMutableData dataWithLength:bytes[i]];
                    [x getBytes:read.mutableBytes
                        bytesPerRow:bytes[i] / down
                         fromRegion:MTLRegionMake2D(0, 0, w, hh)
                        mipmapLevel:i];
                    readBack |= (memcmp(read.bytes, data[i], bytes[i]) != 0) << i;
                    copied |= (memcmp(back[i].contents, data[i], bytes[i]) != 0) << i;
                }
                if (shader | readBack | copied) {
                    wrong++;
                    printf("FAIL format %u %s, levels (bits) %x in the shader, %x read back, %x copied to a "
                           "buffer; %s\n",
                           h.format, ways[way], shader, readBack, copied, first);
                }
            }
            if (wrong > 0)
                bad++;
            else if (wrong == 0)
                good++;
        }
        printf("%d formats good, %d wrong, %d missing\n", good, bad, missing);
        printf("%s\n", bad || missing ? "FAIL" : "all good");
        return bad || missing ? 1 : 0;
    }
}
