/* compressed: colour buffers that a shader could also write to, as Apple's OpenGL makes all of its textures, hold every bit that
 * is drawn into them, whether the GPU keeps them compressed or not: drawn, copied by a draw, read back, written to by a kernel in
 * between, and drawn into again in part. Prints what a copy of a whole picture takes.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

enum { W = 1280, H = 720 };
static NSString *const source =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "vertex float4 v(uint n [[vertex_id]]) { return float4(n == 1 ? 3 : -1, n == 2 ? 3 : -1, 0, 1); }\n"
     "static uint4 bits(uint2 p, uint seed) { /* flat, a slope, noise: one third of the picture each */\n"
     "    if (p.x < 427) return uint4(0x3c00, 0x1234, 0x7bff, 0x3800) + seed;\n"
     "    if (p.x < 854) return uint4(p.x, p.y, p.x + p.y, seed) * 7 & 0x7bff;\n"
     "    uint4 x = uint4(p.x, p.y, p.x ^ p.y * 31, seed + p.y) * uint4(2654435761u, 1597334677u, "
     "3812015801u, 958282561u);\n"
     "    x ^= x >> 13; x *= 0x5bd1e995; x ^= x >> 15;\n"
     "    return x & 0xfbff; }\n" /* no infinity and no NaN, which need not keep their bits */
     "fragment half4 half_bits(float4 at [[position]], constant uint &seed [[buffer(0)]]) {\n"
     "    const uint4 b = bits(uint2(at.xy), seed); return as_type<half4>(ushort4(select(b, b & 0x7bff, (b & "
     "0x7c00) == 0x7c00))); }\n"
     "fragment float4 byte_bits(float4 at [[position]], constant uint &seed [[buffer(0)]]) {\n"
     "    return float4(bits(uint2(at.xy), seed) & 255) / 255; }\n"
     "fragment float4 copy(float4 at [[position]], texture2d<float> t [[texture(0)]]) { return "
     "t.read(uint2(at.xy)); }\n"
     "kernel void store(uint2 p [[thread_position_in_grid]], texture2d<float, access::write> t "
     "[[texture(0)]]) {\n"
     "    t.write(float4(0.25, 0.5, 0.75, 1), p + 100); }\n";

static id<MTLDevice> device;
static id<MTLCommandQueue> queue;
static id<MTLLibrary> library;

static id<MTLTexture> texture(MTLPixelFormat format, MTLTextureUsage usage, unsigned levels) {
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                                 width:W
                                                                                height:H
                                                                             mipmapped:NO];
    t.usage = usage;
    t.mipmapLevelCount = levels;
    t.storageMode = MTLStorageModeShared;
    return [device newTextureWithDescriptor:t];
}

static id<MTLRenderPipelineState> pipeline(NSString *name, MTLPixelFormat format) {
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [library newFunctionWithName:@"v"];
    p.fragmentFunction = [library newFunctionWithName:name];
    p.colorAttachments[0].pixelFormat = format;
    return [device newRenderPipelineStateWithDescriptor:p error:nil];
}

static void draw(id<MTLCommandBuffer> c, id<MTLRenderPipelineState> how, id<MTLTexture> into,
                 id<MTLTexture> from, uint32_t seed, MTLScissorRect part) {
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
    pass.colorAttachments[0].texture = into;
    pass.colorAttachments[0].loadAction = part.width == W ? MTLLoadActionDontCare : MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:pass];
    [e setRenderPipelineState:how];
    [e setScissorRect:part];
    [e setFragmentBytes:&seed length:4 atIndex:0];
    if (from) [e setFragmentTexture:from atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
}

static NSData *pixels(id<MTLTexture> t, unsigned size) {
    NSMutableData *d = [NSMutableData dataWithLength:W * H * size];
    [t getBytes:d.mutableBytes bytesPerRow:W * size fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
    return d;
}

static int same(NSData *a, NSData *b, const char *format, const char *what) {
    if ([a isEqual:b]) return 0;
    const uint8_t *x = a.bytes, *y = b.bytes;
    size_t first = 0, count = 0;
    for (size_t i = 0; i < a.length; i++)
        if (x[i] != y[i] && !count++) first = i;
    printf("FAIL %s, %s: %zu bytes, the first at %zu\n", format, what, count, first);
    return 1;
}

int main(void) {
    @autoreleasepool {
        device = MTLCreateSystemDefaultDevice();
        queue = [device newCommandQueue];
        NSError *error = nil;
        library = [device newLibraryWithSource:source options:nil error:&error];
        if (!library) return printf("FAIL %s\n", error.localizedDescription.UTF8String), 1;
        id<MTLComputePipelineState> store =
            [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"store"] error:&error];
        static const struct {
            MTLPixelFormat format;
            unsigned size;
            const char *name;
        } formats[] = {
            {MTLPixelFormatRGBA8Unorm, 4, "RGBA8Unorm"},     {MTLPixelFormatBGRA8Unorm, 4, "BGRA8Unorm"},
            {MTLPixelFormatRGB10A2Unorm, 4, "RGB10A2Unorm"}, {MTLPixelFormatRGBA16Float, 8, "RGBA16Float"},
            {MTLPixelFormatR32Float, 4, "R32Float"},         {MTLPixelFormatRG11B10Float, 4, "RG11B10Float"},
            {MTLPixelFormatRG16Float, 4, "RG16Float"},       {MTLPixelFormatR8Unorm, 1, "R8Unorm"}};
        const MTLTextureUsage plain = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        const MTLTextureUsage every = plain | MTLTextureUsageShaderWrite | MTLTextureUsagePixelFormatView;
        const MTLScissorRect whole = {0, 0, W, H}, part = {333, 111, 500, 400};
        int bad = 0;
        for (unsigned i = 0; i < sizeof(formats) / sizeof(*formats); i++) {
            const char *name = formats[i].name;
            const unsigned size = formats[i].size;
            id<MTLRenderPipelineState> paint =
                pipeline(size == 8 ? @"half_bits" : @"byte_bits", formats[i].format);
            id<MTLRenderPipelineState> copy = pipeline(@"copy", formats[i].format);
            /* The wanted bytes come through a texture that a kernel writes to first, which none of this compresses */
            id<MTLTexture> wanted = texture(formats[i].format, every, 1);
            [wanted replaceRegion:MTLRegionMake2D(0, 0, 1, 1)
                      mipmapLevel:0
                        withBytes:(uint64_t[]){0}
                      bytesPerRow:W * size];
            id<MTLTexture> a = texture(formats[i].format, every, 1), b = texture(formats[i].format, every, 1);
            id<MTLCommandBuffer> c = [queue commandBuffer];
            draw(c, paint, wanted, nil, 1, whole);
            draw(c, paint, a, nil, 1, whole);
            draw(c, copy, b, a, 0, whole);
            [c commit];
            [c waitUntilCompleted];
            NSData *first = pixels(wanted, size);
            bad += same(first, pixels(a, size), name, "drawn") + same(first, pixels(b, size), name, "copied");

            c = [queue commandBuffer]; /* a part of it again, over what is there */
            draw(c, paint, wanted, nil, 77, part);
            draw(c, paint, b, nil, 77, part);
            draw(c, copy, a, b, 0, whole);
            [c commit];
            [c waitUntilCompleted];
            bad += same(pixels(wanted, size), pixels(a, size), name, "drawn in part");

            c = [queue commandBuffer]; /* by a kernel, and then drawn into */
            for (id<MTLTexture> t in @[ wanted, a ]) {
                id<MTLComputeCommandEncoder> e = [c computeCommandEncoder];
                [e setComputePipelineState:store];
                [e setTexture:t atIndex:0];
                [e dispatchThreads:MTLSizeMake(640, 320, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
                [e endEncoding];
                draw(c, paint, t, nil, 5, (MTLScissorRect){600, 300, 300, 300});
            }
            draw(c, copy, b, a, 0, whole);
            [c commit];
            [c waitUntilCompleted];
            first = pixels(wanted, size);
            bad += same(first, pixels(a, size), name, "written by a kernel") +
                   same(first, pixels(b, size), name, "copied after that");

            id<MTLTexture> x = texture(formats[i].format, every, 1), y = texture(formats[i].format, every, 1);
            c = [queue commandBuffer];
            draw(c, paint, x, nil, 1, whole);
            [c commit];
            [c waitUntilCompleted];
            const double start = NSProcessInfo.processInfo.systemUptime;
            for (int n = 0; n < 20; n++) {
                c = [queue commandBuffer];
                for (int k = 0; k < 10; k++)
                    draw(c, copy, k & 1 ? x : y, k & 1 ? y : x, 0, whole);
                [c commit];
            }
            [c waitUntilCompleted];
            printf("%-13s %.2f ms a copy\n", name,
                   (NSProcessInfo.processInfo.systemUptime - start) / 200 * 1e3);
        }
        printf("%s\n", bad ? "WRONG" : "all good");
        return bad != 0;
    }
}
