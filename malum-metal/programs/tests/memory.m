/* memory: tens of thousands of small buffers, each with its own bytes for the CPU and the GPU; small data for draws and
 * dispatches in a program that keeps the finished encoders, as one does that drains no autorelease pool; and vertices from
 * a new buffer for each picture. Luanti does the first two, OpenArena the last.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "kernel void add(device uint*b[[buffer(0)]],constant uint*n[[buffer(1)]],uint "
     "i[[thread_position_in_grid]]){"
     " b[i]+=n[0]+i; }\n"
     "struct V{float4 p[[position]];float4 c;};\n"
     "struct In{float2 p[[attribute(0)]];};\n"
     "vertex V v(In in[[stage_in]],constant float4&c[[buffer(0)]]){"
     " V o; o.p=float4(in.p,0,1); o.c=c; return o; }\n"
     "fragment float4 f(V i[[stage_in]],constant float4&c[[buffer(0)]]){ return i.c+c; }";
enum { MANY = 40000 };
static size_t length_of(unsigned i) {
    return 4u * (1u + i * 37u % 700u);
}
int main(void) {
    id<MTLDevice> d = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> q = [d newCommandQueue];
    NSError *e = nil;
    id<MTLLibrary> lib = [d newLibraryWithSource:src options:nil error:&e];
    id<MTLComputePipelineState> add =
        lib ? [d newComputePipelineStateWithFunction:[lib newFunctionWithName:@"add"] error:&e] : nil;
    MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
    rd.vertexFunction = [lib newFunctionWithName:@"v"];
    rd.fragmentFunction = [lib newFunctionWithName:@"f"];
    rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    rd.vertexDescriptor = [MTLVertexDescriptor vertexDescriptor];
    rd.vertexDescriptor.attributes[0].format = MTLVertexFormatFloat2;
    rd.vertexDescriptor.attributes[0].bufferIndex = 1;
    rd.vertexDescriptor.layouts[1].stride = 8;
    id<MTLRenderPipelineState> draw = lib ? [d newRenderPipelineStateWithDescriptor:rd error:&e] : nil;
    int bad = 0;
    if (!add || !draw) return printf("FAIL no pipelines: %s\n", e.localizedDescription.UTF8String), 1;

    /* every buffer is all zeros at first and shares no byte with another; the GPU changes every eighth */
    __strong id<MTLBuffer> *all = (__strong id<MTLBuffer> *)calloc(MANY, sizeof *all);
    const uint64_t before = d.currentAllocatedSize;
    size_t sum = 0, missing = 0, dirty = 0, wrong = 0;
    for (int round = 0; round < 2; round++) {
        for (unsigned i = round; i < MANY; i += round + 1) { /* the second time in the places of old ones */
            const size_t n = length_of(i);
            all[i] = nil;
            @autoreleasepool {
                all[i] = [d newBufferWithLength:n options:0];
            }
            uint32_t *w = (uint32_t *)all[i].contents;
            if (!w) {
                missing++;
                continue;
            }
            for (size_t k = 0; k < n / 4; k++) {
                dirty += w[k] != 0;
                w[k] = i * 1000u + (uint32_t)k;
            }
        }
    }
    for (unsigned i = 0; i < MANY; i++)
        sum += length_of(i);
    const uint64_t used = d.currentAllocatedSize - before;
    @autoreleasepool {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> x = [cb computeCommandEncoder];
        [x setComputePipelineState:add];
        for (unsigned i = 0; i < MANY; i += 8) {
            [x setBuffer:all[i] offset:0 atIndex:0];
            [x setBuffer:all[i + 1] offset:0 atIndex:1];
            [x dispatchThreads:MTLSizeMake(length_of(i) / 4, 1, 1)
                threadsPerThreadgroup:MTLSizeMake(32, 1, 1)];
        }
        [x endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.error) printf("FAIL %s\n", cb.error.localizedDescription.UTF8String), bad++;
    }
    for (unsigned i = 0; i < MANY && !missing; i++) {
        const uint32_t *w = (const uint32_t *)all[i].contents;
        for (size_t k = 0; k < length_of(i) / 4; k++) {
            const uint32_t added = i % 8 ? 0u : (i + 1u) * 1000u + (uint32_t)k;
            wrong += w[k] != i * 1000u + (uint32_t)k + added;
        }
    }
    if (missing || dirty || wrong)
        printf("FAIL %zu buffers missing, %zu words not 0 at first, %zu wrong at the end\n", missing, dirty,
               wrong),
            bad++;
    printf("%d buffers with %zu MiB take %llu MiB\n", MANY, sum >> 20, used >> 20);
    if (used > 3 * sum) printf("FAIL that is more than three times as much\n"), bad++;
    for (unsigned i = 0; i < MANY; i++)
        all[i] = nil;

    /* pictures, all of whose objects stay */
    NSMutableArray *kept = [NSMutableArray new];
    id<MTLBuffer> words = [d newBufferWithLength:256 options:0];
    MTLTextureDescriptor *td =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                           width:64
                                                          height:64
                                                       mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> target = [d newTextureWithDescriptor:td];
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    uint64_t early = 0;
    id<MTLCommandBuffer> last = nil;
    for (int picture = 0; picture < 600; picture++) {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> x = [cb renderCommandEncoderWithDescriptor:pass];
        [x setRenderPipelineState:draw];
        @autoreleasepool {
            const float corners[6] = {-1, -1, 3, -1, -1, 3};
            id<MTLBuffer> vertices = [d newBufferWithLength:300000 options:0];
            memcpy(vertices.contents, corners, sizeof corners);
            [x setVertexBuffer:vertices offset:0 atIndex:1];
        }
        for (int k = 0; k < 8; k++) {
            const float a[4] = {picture % 2 ? .25f : 0, 0, 0, .5f}, b[4] = {0, .5f, 0, .5f};
            [x setVertexBytes:a length:sizeof a atIndex:0];
            [x setFragmentBytes:b length:sizeof b atIndex:0];
            [x drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
        [x endEncoding];
        id<MTLComputeCommandEncoder> y = [cb computeCommandEncoder];
        [y setComputePipelineState:add];
        [y setBuffer:words offset:0 atIndex:0];
        [y setBytes:&(uint32_t){1} length:4 atIndex:1];
        [y dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [y endEncoding];
        [cb commit];
        [kept addObjectsFromArray:@[ cb, x, y ]];
        last = cb;
        if (picture == 100) early = d.currentAllocatedSize;
    }
    [last waitUntilCompleted];
    const uint64_t late = d.currentAllocatedSize;
    uint8_t p[4] = {0};
    [target getBytes:p bytesPerRow:256 fromRegion:MTLRegionMake2D(31, 31, 1, 1) mipmapLevel:0];
    if (abs(p[0] - 64) > 1 || abs(p[1] - 128) > 1 || p[2] || p[3] != 255)
        printf("FAIL the last picture is %d,%d,%d,%d\n", p[0], p[1], p[2], p[3]), bad++;
    for (uint32_t i = 0; i < 64; i++) {
        if (((uint32_t *)words.contents)[i] != 600 * (1 + i)) {
            printf("FAIL word %u is %u\n", i, ((uint32_t *)words.contents)[i]), bad++;
            break;
        }
    }
    printf("%llu MiB after 100 pictures, %llu MiB after 600\n", early >> 20, late >> 20);
    if (!early || late > early + (32u << 20)) printf("FAIL memory grows, or is not counted\n"), bad++;
    puts(bad ? "BAD" : "all good");
    return bad != 0;
}
