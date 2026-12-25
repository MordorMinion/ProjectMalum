/* nomem: work while there is no GPU memory left may fail, but must not crash, and nothing made then may be broken for ever:
 * when there is memory again, the same objects draw and compute what they should. Run with MALUM_GPU_LIMIT=67108864.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n constant uint n[[function_constant(0)]];\n"
     "struct V{float4 p[[position]];float2 t;};\n"
     "vertex V v(uint i[[vertex_id]]){ V o; o.t=float2(i==1?2:0,i==2?2:0); "
     "o.p=float4(o.t.x*2-1,1-o.t.y*2,0,1); return "
     "o; }\n"
     "fragment float4 f(V i[[stage_in]],texture2d<float> t[[texture(0)]],constant float4&c[[buffer(0)]]){"
     " constexpr sampler s(filter::nearest); float4 r=t.sample(s,i.t)*c; for(uint k=0;k<n%7;k++) r=r.gbra;"
     " return r+float4(n%256,0,0,0)/255; }\n"
     "struct M{float4 p[[position]];float n[[flat]];};\n"
     "vertex M mv(uint i[[vertex_id]],uint n[[instance_id]]){ M o; o.p=float4(i==1?3:-1,i==2?3:-1,"
     " 1-float((n*7)%6000)/6001,1); o.n=float((n*7)%6000); return o; }\n"
     "fragment float4 mf(M i[[stage_in]]){ return i.n==5999?float4(.5,2,0,1):float4(0,0,9,1); }\n"
     "kernel void k(device uint*b[[buffer(0)]],uint i[[thread_position_in_grid]]){ b[i]=i*n+7; }";
enum { SIDE = 256, KINDS = 40 };
static id<MTLDevice> d;
static id<MTLCommandQueue> q;
static id<MTLRenderPipelineState> draws[KINDS];
static id<MTLComputePipelineState> kernels[KINDS];
static id<MTLTexture> sources[KINDS], targets[KINDS];
static id<MTLBuffer> words[KINDS];

/* What is missing of the objects of kind k; false: some of them could not be made */
static bool make_memory(uint32_t k) {
    MTLTextureDescriptor *td =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                           width:SIDE
                                                          height:SIDE
                                                       mipmapped:NO];
    if (!sources[k]) sources[k] = [d newTextureWithDescriptor:td];
    td.usage = MTLTextureUsageRenderTarget;
    if (!targets[k]) targets[k] = [d newTextureWithDescriptor:td];
    if (!words[k]) words[k] = [d newBufferWithLength:SIDE * SIDE * 4 options:0];
    return sources[k] && targets[k] && words[k];
}
static bool make_programs(id<MTLLibrary> lib, uint32_t k) {
    MTLFunctionConstantValues *v = [MTLFunctionConstantValues new];
    const uint32_t n = k + 1;
    [v setConstantValue:&n type:MTLDataTypeUInt atIndex:0];
    if (!draws[k]) {
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
        rd.vertexFunction = [lib newFunctionWithName:@"v"];
        rd.fragmentFunction = [lib newFunctionWithName:@"f" constantValues:v error:NULL];
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        rd.colorAttachments[0].blendingEnabled = k % 2; /* some of them with a shader for it */
        rd.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorZero;
        draws[k] = [d newRenderPipelineStateWithDescriptor:rd error:NULL];
    }
    if (!kernels[k])
        kernels[k] = [d newComputePipelineStateWithFunction:[lib newFunctionWithName:@"k"
                                                                      constantValues:v
                                                                               error:NULL]
                                                      error:NULL];
    return draws[k] && kernels[k];
}
/* Draws and computes with kind k; 0: all is right */
static int use(uint32_t k) {
    static uint32_t in[SIDE * SIDE], out[SIDE * SIDE];
    for (uint32_t i = 0; i < SIDE * SIDE; i++)
        in[i] = 0xff000000u | (i & 255) << 8 | (i >> 8) << 16;
    const MTLRegion all = MTLRegionMake2D(0, 0, SIDE, SIDE);
    [sources[k] replaceRegion:all mipmapLevel:0 withBytes:in bytesPerRow:SIDE * 4];
    memset(words[k].contents, 0, SIDE * SIDE * 4);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
    pass.colorAttachments[0].texture = targets[k];
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:pass];
    const float one[4] = {1, 1, 1, 1};
    [r setRenderPipelineState:draws[k]];
    [r setFragmentTexture:sources[k] atIndex:0];
    [r setFragmentBytes:one length:sizeof one atIndex:0];
    [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [r endEncoding];
    id<MTLComputeCommandEncoder> x = [cb computeCommandEncoder];
    [x setComputePipelineState:kernels[k]];
    [x setBuffer:words[k] offset:0 atIndex:0];
    [x dispatchThreads:MTLSizeMake(SIDE * SIDE, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    [x endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    memset(out, 0, sizeof out);
    [targets[k] getBytes:out bytesPerRow:SIDE * 4 fromRegion:all mipmapLevel:0];
    unsigned pixels = 0, wrong = 0;
    const uint32_t n = k + 1;
    for (uint32_t i = 0; i < SIDE * SIDE; i++) {
        int c[3] = {0, (int)(i & 255), (int)(i >> 8)};
        for (uint32_t j = 0; j < n % 7; j++) {
            const int first = c[0];
            c[0] = c[1], c[1] = c[2], c[2] = first;
        }
        c[0] = c[0] + (int)n > 255 ? 255 : c[0] + (int)n;
        bool near = true;
        for (int j = 0; j < 3; j++)
            near &= abs((int)(out[i] >> 8 * j & 255) - c[j]) <= 1;
        pixels += !near;
        wrong += ((uint32_t *)words[k].contents)[i] != i * n + 7;
    }
    if (pixels || wrong) printf("     kind %u: %u pixels and %u words wrong\n", k, pixels, wrong);
    return pixels || wrong;
}
/* A picture that needs more memory of the driver's own: samples, depth, 16-bit colors and many triangles; then a copy of it
 * by the GPU. 0: all is right */
static int heavy_in_pool(id<MTLRenderPipelineState> many, id<MTLDepthStencilState> depth) {
    enum { WIDE = 480, HIGH = 270 };
    MTLTextureDescriptor *td =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                           width:WIDE
                                                          height:HIGH
                                                       mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModePrivate;
    id<MTLTexture> plain = [d newTextureWithDescriptor:td];
    td.textureType = MTLTextureType2DMultisample;
    td.sampleCount = 4;
    id<MTLTexture> samples = [d newTextureWithDescriptor:td];
    td.pixelFormat = MTLPixelFormatDepth32Float;
    id<MTLTexture> far = [d newTextureWithDescriptor:td];
    id<MTLBuffer> copy = [d newBufferWithLength:WIDE * HIGH * 8 options:0];
    if (!plain || !samples || !far || !copy) return -1;
    memset(copy.contents, 0, copy.length);
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
    pass.colorAttachments[0].texture = samples;
    pass.colorAttachments[0].resolveTexture = plain;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
    pass.depthAttachment.texture = far;
    pass.depthAttachment.loadAction = MTLLoadActionClear;
    pass.depthAttachment.clearDepth = 1;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:pass];
    [r setRenderPipelineState:many];
    [r setDepthStencilState:depth];
    [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3 instanceCount:6000];
    [r endEncoding];
    id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
    [b copyFromTexture:plain
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(WIDE, HIGH, 1)
                        toBuffer:copy
               destinationOffset:0
          destinationBytesPerRow:WIDE * 8
        destinationBytesPerImage:0];
    [b endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    unsigned wrong = 0;
    for (int i = 0; i < WIDE * HIGH; i++) {
        const uint16_t *c = (const uint16_t *)copy.contents + 4 * i;
        wrong +=
            c[0] != 0x3800 || c[1] != 0x4000 || c[3] != 0x3c00; /* .5, 2, any, 1: the nearest instance's */
    }
    return (int)wrong;
}
/* (-contents leaves the buffer in the pool, 1 MiB each time) */
static int heavy(id<MTLRenderPipelineState> many, id<MTLDepthStencilState> depth) {
    @autoreleasepool {
        return heavy_in_pool(many, depth);
    }
}
int main(void) {
    @autoreleasepool {
        d = MTLCreateSystemDefaultDevice();
        q = [d newCommandQueue];
        NSError *e = nil;
        id<MTLLibrary> lib = [d newLibraryWithSource:src options:nil error:&e];
        if (!lib || !getenv("MALUM_GPU_LIMIT"))
            return printf("FAIL no library, or no MALUM_GPU_LIMIT: %s\n", e.localizedDescription.UTF8String),
                   1;
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
        rd.vertexFunction = [lib newFunctionWithName:@"mv"];
        rd.fragmentFunction = [lib newFunctionWithName:@"mf"];
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
        rd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        rd.rasterSampleCount = 4;
        id<MTLRenderPipelineState> many = [d newRenderPipelineStateWithDescriptor:rd error:&e];
        MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new];
        dd.depthCompareFunction = MTLCompareFunctionLess;
        dd.depthWriteEnabled = YES;
        id<MTLDepthStencilState> depth = [d newDepthStencilStateWithDescriptor:dd];
        int bad = 0;
        if (!many || !depth || heavy(many, depth)) puts("FAIL the large picture before all that"), bad++;
        for (uint32_t k = 0; k < KINDS; k++) {
            /* all memory taken, but for a little that is different each time; the first half has its textures before that */
            bool memory = k < KINDS / 2 && make_memory(k), programs = false;
            @autoreleasepool {
                NSMutableArray *held = [NSMutableArray new];
                for (size_t n = 1u << 20; n >= 1u << 14; n /= 2)
                    for (id<MTLBuffer> b; held.count < 9000 && (b = [d newBufferWithLength:n + 1 options:0]);)
                        [held addObject:b];
                for (uint32_t i = 0; i < k % (KINDS / 2) && held.count; i++)
                    [held removeLastObject];
                @autoreleasepool {
                    memory = make_memory(k), programs = make_programs(lib, k);
                    if (memory && programs) use(k);
                    const int large = heavy(many, depth);
                    if (large > 0) printf("     the large picture: %d pixels wrong\n", large);
                }
            }
            printf("     kind %u without memory: textures %s, programs %s\n", k, memory ? "made" : "refused",
                   programs ? "made" : "refused");
            /* and with memory again */
            const int large = heavy(many, depth);
            if (large) printf("FAIL the large picture after kind %u: %d\n", k, large), bad++;
            if (!make_memory(k) || !make_programs(lib, k)) {
                printf("FAIL kind %u cannot be made\n", k), bad++;
            } else if (use(k)) {
                printf("FAIL kind %u is broken for good\n", k), bad++;
            }
        }
        for (uint32_t k = 0; k < KINDS; k++)
            if (use(k)) printf("FAIL kind %u at the end\n", k), bad++;
        puts(bad ? "BAD" : "all good");
        return bad != 0;
    }
}
