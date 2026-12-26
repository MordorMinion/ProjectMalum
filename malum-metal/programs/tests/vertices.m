/* vertices: vertex buffers whose stride comes with the draw (MTLBufferLayoutStrideDynamic), for vertices and instances, and
 * attributes with several channels in one word, and a buffer that is a vertex stream and an argument of the shader at once.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "struct In{ float2 at[[attribute(0)]]; float3 colour[[attribute(1)]]; float2 move[[attribute(2)]]; };\n"
     "struct Out{ float4 at[[position]]; float3 colour; };\n"
     "vertex Out v(In i[[stage_in]]){ return {float4(i.at+i.move,0,1),i.colour}; }\n"
     "fragment float4 f(Out i[[stage_in]]){ return float4(i.colour,1); }\n"
     "struct Word{ float4 v[[attribute(0)]]; }; struct Same{ float4 at[[position]]; float4 v[[flat]]; };\n"
     "vertex Same w(Word i[[stage_in]],uint n[[vertex_id]]){ return {float4(n==1?3:-1,n==2?3:-1,0,1),i.v}; "
     "}\n"
     "fragment float4 g(Same i[[stage_in]]){ return i.v; }\n"
     "vertex Same both(Word i[[stage_in]],uint n[[vertex_id]],const device float4 *raw[[buffer(0)]])"
     "{ return {float4(n==1?3:-1,n==2?3:-1,0,1),float4(i.v.xy,raw[n].zw)}; }\n"
     "vertex Same n(uint n[[vertex_id]]){ return {float4(n==1?3:-1,n==2?3:-1,0,1),float4(n+1)}; }";
enum { SIZE = 32, WAYS = 12 };
/* One draw with the same word at each vertex; what it was read as comes back in a float target. */
static int word(id<MTLDevice> d, id<MTLCommandQueue> q, id<MTLLibrary> lib, MTLVertexFormat format,
                uint32_t bits, const float want[4]) {
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    const BOOL both = format == MTLVertexFormatFloat4;
    if (format) {
        pd.vertexDescriptor = [MTLVertexDescriptor new];
        pd.vertexDescriptor.attributes[0].format = format;
        pd.vertexDescriptor.layouts[0].stride = both ? 16 : 4;
    }
    pd.vertexFunction = [lib newFunctionWithName:both ? @"both" : format ? @"w" : @"n"];
    pd.fragmentFunction = [lib newFunctionWithName:@"g"];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    NSError *e = nil;
    id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:pd error:&e];
    if (!p) return printf("FAIL format %d: %s\n", (int)format, e.localizedDescription.UTF8String), 1;
    MTLTextureDescriptor *td =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                           width:4
                                                          height:4
                                                       mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> t = [d newTextureWithDescriptor:td];
    MTLRenderPassDescriptor *rd = [MTLRenderPassDescriptor new];
    rd.colorAttachments[0].texture = t;
    rd.colorAttachments[0].loadAction = MTLLoadActionClear;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> x = [cb renderCommandEncoderWithDescriptor:rd];
    [x setRenderPipelineState:p];
    if (both) {
        float three[3][4];
        for (int i = 0; i < 3; i++)
            memcpy(three[i], want, 16);
        [x setVertexBytes:three length:48 atIndex:0];
    } else {
        [x setVertexBytes:(uint32_t[]){bits, bits, bits} length:12 atIndex:0];
    }
    [x drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [x endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    float px[4][4][4];
    [t getBytes:px bytesPerRow:64 fromRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0];
    for (int k = 0; k < 4; k++)
        if (fabsf(px[1][2][k] - want[k]) > 1e-5f)
            return printf("FAIL format %d, word %08x: %g %g %g %g, not %g %g %g %g\n", (int)format, bits,
                          px[1][2][0], px[1][2][1], px[1][2][2], px[1][2][3], want[0], want[1], want[2],
                          want[3]),
                   1;
    return 0;
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        NSError *e = nil;
        int bad = 0;
        id<MTLLibrary> lib = [d newLibraryWithSource:src options:nil error:&e];
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        MTLVertexDescriptor *vd = [MTLVertexDescriptor new];
        const MTLVertexFormat format[] = {MTLVertexFormatFloat2, MTLVertexFormatFloat3,
                                          MTLVertexFormatFloat2};
        const int from[] = {0, 8, 0}, buffer[] = {3, 3, 5};
        for (int i = 0; i < 3; i++) {
            vd.attributes[i].format = format[i];
            vd.attributes[i].offset = from[i];
            vd.attributes[i].bufferIndex = buffer[i];
        }
        vd.layouts[3].stride = vd.layouts[5].stride = MTLBufferLayoutStrideDynamic;
        vd.layouts[5].stepFunction = MTLVertexStepFunctionPerInstance;
        pd.vertexDescriptor = vd;
        pd.vertexFunction = [lib newFunctionWithName:@"v"];
        pd.fragmentFunction = [lib newFunctionWithName:@"f"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:pd error:&e];
        if (!p) return printf("FAIL no pipeline: %s\n", e.localizedDescription.UTF8String), 1;
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:SIZE
                                                              height:SIZE
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget;
        /* more ways than the driver keeps vertex states, twice, so that it also makes some again */
        for (int n = 0; n < 2 * WAYS; n++) {
            const int way = n % WAYS, stride = 20 + 4 * way, step = 8 + 12 * way, offset = way % 3 * 16;
            const float c[3] = {way / 15.0f, 1 - way / 15.0f, 0.5f};
            id<MTLBuffer> vertices = [d newBufferWithLength:4096 options:0],
                          moves = [d newBufferWithLength:4096 options:0];
            memset(vertices.contents, 0x7f, 4096);
            memset(moves.contents, 0x7f, 4096);
            for (int i = 0; i < 3; i++) {
                const float at[5] = {i == 1 ? 1 : -1, i == 2 ? 3 : -1, c[0], c[1], c[2]};
                memcpy((char *)vertices.contents + offset + i * stride, at, sizeof(at));
            }
            /* the second instance goes to the right half: a triangle covers one half of the picture up to its slope */
            for (int i = 0; i < 2; i++)
                memcpy((char *)moves.contents + i * step, (float[]){(float)i, 0}, 8);
            id<MTLTexture> t = [d newTextureWithDescriptor:td];
            MTLRenderPassDescriptor *rd = [MTLRenderPassDescriptor new];
            rd.colorAttachments[0].texture = t;
            rd.colorAttachments[0].loadAction = MTLLoadActionClear;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLRenderCommandEncoder> x = [cb renderCommandEncoderWithDescriptor:rd];
            [x setRenderPipelineState:p];
            if (way % 4 == 0) {
                [x setVertexBuffer:vertices offset:offset attributeStride:stride atIndex:3];
            } else if (way % 4 == 1) {
                [x setVertexBuffer:vertices offset:0 atIndex:3];
                [x setVertexBufferOffset:offset attributeStride:stride atIndex:3];
            } else if (way % 4 == 2) {
                [x setVertexBytes:(char *)vertices.contents + offset
                             length:3 * stride
                    attributeStride:stride
                            atIndex:3];
            } else {
                const id<MTLBuffer> two[] = {vertices, nil};
                [x setVertexBuffers:two
                             offsets:(NSUInteger[]){offset, 0}
                    attributeStrides:(NSUInteger[]){stride, MTLAttributeStrideStatic}
                           withRange:NSMakeRange(3, 2)];
            }
            [x setVertexBuffer:moves offset:0 attributeStride:step atIndex:5];
            [x drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3 instanceCount:2];
            [x endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            uint8_t px[SIZE][SIZE][4];
            [t getBytes:px bytesPerRow:SIZE * 4 fromRegion:MTLRegionMake2D(0, 0, SIZE, SIZE) mipmapLevel:0];
            BOOL ok = cb.status == MTLCommandBufferStatusCompleted;
            /* bottom left: the first instance, just right of the middle: the second */
            for (int side = 0; side < 2; side++)
                for (int k = 0; k < 3; k++)
                    ok &= abs(px[SIZE - 2][1 + side * SIZE / 2][k] - (int)lroundf(c[k] * 255)) <= 1;
            if (!ok)
                printf("FAIL stride %d, step %d, offset %d: %d %d %d and %d %d %d, not %.0f %.0f %.0f\n",
                       stride, step, offset, px[SIZE - 2][1][0], px[SIZE - 2][1][1], px[SIZE - 2][1][2],
                       px[SIZE - 2][1 + SIZE / 2][0], px[SIZE - 2][1 + SIZE / 2][1],
                       px[SIZE - 2][1 + SIZE / 2][2], c[0] * 255, c[1] * 255, c[2] * 255),
                    bad++;
        }
        /* x in the lowest bits; 11 and 10 bit floats have 5 bits for the exponent */
        bad += word(d, q, lib, MTLVertexFormatUInt1010102Normalized, 1023u | 0u << 10 | 341u << 20 | 2u << 30,
                    (float[]){1, 0, 341 / 1023.0f, 2 / 3.0f});
        bad += word(d, q, lib, MTLVertexFormatInt1010102Normalized,
                    511u | (-511 & 1023u) << 10 | 73u << 20 | 3u << 30, (float[]){1, -1, 73 / 511.0f, -1});
        bad += word(d, q, lib, MTLVertexFormatFloatRG11B10,
                    15u << 6 | (16u << 6 | 32u) << 11 | (14u << 5 | 8u) << 22, (float[]){1, 3, 0.625f, 1});
        /* whole numbers for a function that wants floats */
        bad += word(d, q, lib, MTLVertexFormatUChar4, 7u | 200u << 8 | 0u << 16 | 255u << 24,
                    (float[]){7, 200, 0, 255});
        bad += word(d, q, lib, MTLVertexFormatShort2, 0xfffbu | 1234u << 16, (float[]){-5, 1234, 0, 1});
        /* no format: each vertex has its number plus one, and flat is the first one's */
        bad += word(d, q, lib, MTLVertexFormatInvalid, 0, (float[]){1, 1, 1, 1});
        /* x and y as a vertex attribute, z and w read by the shader out of the same buffer */
        bad += word(d, q, lib, MTLVertexFormatFloat4, 0, (float[]){0.25f, 0.5f, 0.75f, 1});
        puts(bad ? "BAD" : "all good");
        return bad != 0;
    }
}
