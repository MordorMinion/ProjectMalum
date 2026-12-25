/* slices: drawing into one slice of an array, a face of a cube, a plane of a 3D texture, a level of them, and into several
 * slices in one pass.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "struct O{float4 p[[position]];}; vertex O whole(uint i[[vertex_id]],constant float&z[[buffer(0)]]){ O "
     "o; "
     "o.p=float4(i==1?3:-1,i==2?3:-1,z,1); return o; }\n"
     "fragment float4 colour(constant float4&c[[buffer(0)]]){ return c; }\n"
     /* one instance a slice, each a column of its own */
     "struct L{float4 p[[position]];uint s[[render_target_array_index]];uint n[[flat]];}; vertex L each(uint "
     "i[[vertex_id]],uint n[[instance_id]]){ "
     "L o; float x=(float(n)+float(i&1))/3-1; o.p=float4(x,i&2?1:-1,float(n)/8,1); o.s=n; o.n=n; return o; "
     "}\n"
     "fragment float4 slice(L i[[stage_in]]){ return float4(float(i.s)/8,float(i.n)/8,0,1); }\n"
     "kernel void depths(depth2d_array<float> t[[texture(0)]],device float*o[[buffer(0)]],constant "
     "uint&l[[buffer(1)]],uint2 g[[thread_position_in_grid]]){ "
     "o[g.y*64+g.x]=t.read(uint2(g.x,0),g.y,l); }";
enum { SIZE = 32 };
/* the first pixel of the column of instance n, whose middle is in it */
#define EDGE(n) ((2 * SIZE * (n) + 5) / 12)
static int bad;
static id<MTLDevice> d;
static id<MTLCommandQueue> q;
static void say(BOOL ok, NSString *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what.UTF8String);
    bad += !ok;
}
static id<MTLRenderPipelineState> make(id<MTLLibrary> l, NSString *v, NSString *f, BOOL depth) {
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    NSError *e = nil;
    p.vertexFunction = [l newFunctionWithName:v];
    p.fragmentFunction = [l newFunctionWithName:f];
    p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    if (depth) p.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    p.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
    id<MTLRenderPipelineState> s = [d newRenderPipelineStateWithDescriptor:p error:&e];
    if (!s) printf("FAIL pipeline: %s\n", e.localizedDescription.UTF8String), bad++;
    return s;
}
int main(void) {
    @autoreleasepool {
        d = MTLCreateSystemDefaultDevice();
        q = [d newCommandQueue];
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        if (!l) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        id<MTLRenderPipelineState> p = make(l, @"whole", @"colour", NO),
                                   pd = make(l, @"whole", @"colour", YES);
        const struct {
            const char *name;
            MTLTextureType type;
            int slices, depth, length;
        } kinds[] = {
            {"an array", MTLTextureType2DArray, 4, 1, 4},
            {"a cube", MTLTextureTypeCube, 6, 1, 1},
            {"an array of cubes", MTLTextureTypeCubeArray, 12, 1, 2},
            {"a 3D texture", MTLTextureType3D, 1, 8, 1},
        };
        /* every slice of both levels in a pass of its own, every third only cleared */
        for (unsigned k = 0; k < sizeof(kinds) / sizeof(*kinds); k++) {
            MTLTextureDescriptor *td = [MTLTextureDescriptor new];
            td.textureType = kinds[k].type;
            td.pixelFormat = MTLPixelFormatRGBA8Unorm;
            td.width = td.height = SIZE;
            td.depth = kinds[k].depth;
            td.arrayLength = kinds[k].length;
            td.mipmapLevelCount = 2;
            td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            id<MTLTexture> t = [d newTextureWithDescriptor:td];
            id<MTLCommandBuffer> c = [q commandBuffer];
            int wrong = 0;
            for (int check = 0; check < 2; check++) {
                for (int level = 0; level < 2; level++) {
                    const int planes = MAX(kinds[k].depth >> level, 1) * kinds[k].slices;
                    for (int n = 0; n < planes; n++) {
                        const float colour[4] = {n / 16.f, level / 2.f + 0.25f, 0, 1};
                        const int plane = kinds[k].depth > 1 ? n : 0, slice = kinds[k].depth > 1 ? 0 : n,
                                  size = SIZE >> level;
                        if (check) {
                            uint8_t px[SIZE * SIZE][4];
                            [t getBytes:px
                                  bytesPerRow:size * 4
                                bytesPerImage:size * size * 4
                                   fromRegion:MTLRegionMake3D(0, 0, plane, size, size, 1)
                                  mipmapLevel:level
                                        slice:slice];
                            for (int i = 0; i < size * size; i++)
                                wrong += abs(px[i][0] - n * 255 / 16) > 1 ||
                                         abs(px[i][1] - (int)(colour[1] * 255)) > 1 ||
                                         px[i][2] != (n % 3 == 2 ? 255 : 0);
                            continue;
                        }
                        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
                        MTLRenderPassColorAttachmentDescriptor *a = rp.colorAttachments[0];
                        a.texture = t;
                        a.level = level;
                        a.slice = slice;
                        a.depthPlane = plane;
                        a.loadAction = MTLLoadActionClear;
                        a.storeAction = MTLStoreActionStore;
                        a.clearColor = MTLClearColorMake(colour[0], colour[1], 1, 1);
                        id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:rp];
                        if (n % 3 != 2) {
                            const float z = 0;
                            [r setRenderPipelineState:p];
                            [r setVertexBytes:&z length:4 atIndex:0];
                            [r setFragmentBytes:colour length:16 atIndex:0];
                            [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                        }
                        [r endEncoding];
                    }
                }
                if (!check) [c commit], [c waitUntilCompleted];
            }
            say(wrong == 0,
                [NSString stringWithFormat:@"every slice of %s and of its second level (%d wrong)",
                                           kinds[k].name, wrong]);
        }
        /* depth into the slices of an array, as shadow maps are made, read by a kernel */
        MTLTextureDescriptor *dd =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                               width:SIZE
                                                              height:SIZE
                                                           mipmapped:NO];
        dd.textureType = MTLTextureType2DArray;
        dd.arrayLength = 6;
        dd.mipmapLevelCount = 2;
        dd.storageMode = MTLStorageModePrivate;
        dd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        id<MTLTexture> depth = [d newTextureWithDescriptor:dd], layered = nil;
        MTLDepthStencilDescriptor *sd = [MTLDepthStencilDescriptor new];
        sd.depthCompareFunction = MTLCompareFunctionLess;
        sd.depthWriteEnabled = YES;
        id<MTLDepthStencilState> less = [d newDepthStencilStateWithDescriptor:sd];
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:SIZE
                                                              height:SIZE
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        id<MTLTexture> flat = [d newTextureWithDescriptor:td];
        id<MTLComputePipelineState> depths =
            [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"depths"] error:&e];
        id<MTLBuffer> out[2] = {[d newBufferWithLength:64 * 6 * 4 options:0],
                                [d newBufferWithLength:64 * 6 * 4 options:0]};
        for (int pass = 0; pass < 2; pass++) {
            id<MTLCommandBuffer> c = [q commandBuffer];
            for (int n = 0; n < (pass ? 1 : 12); n++) {
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
                rp.colorAttachments[0].texture = flat;
                rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                rp.colorAttachments[0].loadAction = MTLLoadActionClear;
                rp.depthAttachment.texture = depth;
                rp.depthAttachment.loadAction = MTLLoadActionClear;
                rp.depthAttachment.storeAction = MTLStoreActionStore;
                rp.depthAttachment.clearDepth = 1;
                if (pass) { /* all six at once, an instance each */
                    td.textureType = MTLTextureTypeCube;
                    layered = [d newTextureWithDescriptor:td];
                    rp.colorAttachments[0].texture = layered;
                    rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
                    rp.renderTargetArrayLength = 6;
                } else {
                    rp.depthAttachment.slice = n / 2;
                    rp.depthAttachment.level = n & 1;
                }
                id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:rp];
                [r setRenderPipelineState:pass ? make(l, @"each", @"slice", YES) : pd];
                [r setDepthStencilState:less];
                if (pass) {
                    [r drawPrimitives:MTLPrimitiveTypeTriangleStrip
                          vertexStart:0
                          vertexCount:4
                        instanceCount:6];
                } else {
                    const float z = (n + 1) / 16.f, colour[4] = {1};
                    [r setVertexBytes:&z length:4 atIndex:0];
                    [r setFragmentBytes:colour length:16 atIndex:0];
                    [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                }
                [r endEncoding];
            }
            for (uint32_t level = 0; level < 2; level++) {
                id<MTLComputeCommandEncoder> k = [c computeCommandEncoder];
                [k setComputePipelineState:depths];
                [k setTexture:depth atIndex:0];
                [k setBuffer:out[level] offset:0 atIndex:0];
                [k setBytes:&level length:4 atIndex:1];
                [k dispatchThreads:MTLSizeMake(SIZE >> level, 6, 1)
                    threadsPerThreadgroup:MTLSizeMake(8, 1, 1)];
                [k endEncoding];
            }
            [c commit];
            [c waitUntilCompleted];
            int wrong = 0;
            for (int level = 0; level < 2 - pass; level++)
                for (int i = 0; i < 6 * (SIZE >> level); i++) {
                    const int x = i % (SIZE >> level), n = i / (SIZE >> level);
                    const BOOL drawn = x >= EDGE(n) && x < EDGE(n + 1);
                    const float want = !pass ? (n * 2 + level + 1) / 16.f : drawn ? n / 8.f : 1;
                    const float have = ((float *)out[level].contents)[n * 64 + x];
                    if (fabsf(have - want) > 1e-4 && wrong++ < 3)
                        printf("     slice %d level %d at %d: %f, not %f\n", n, level, x, have, want);
                }
            say(wrong == 0,
                pass ? @"depth of six slices in one pass" : @"depth into each slice and level of an array");
        }
        int wrong = 0;
        for (int n = 0; n < 6; n++) {
            uint8_t px[SIZE][SIZE][4];
            [layered getBytes:px
                  bytesPerRow:SIZE * 4
                bytesPerImage:0
                   fromRegion:MTLRegionMake2D(0, 0, SIZE, SIZE)
                  mipmapLevel:0
                        slice:n];
            for (int i = 0; i < SIZE * SIZE; i++) {
                const int x = i % SIZE;
                const BOOL drawn = x >= EDGE(n) && x < EDGE(n + 1);
                const uint8_t *c = px[i / SIZE][x];
                const int want = drawn ? n * 255 / 8 : 0;
                if ((abs(c[0] - want) > 1 || abs(c[1] - want) > 1 || c[2] != (drawn ? 0 : 255)) &&
                    wrong++ < 3)
                    printf("     face %d at %d,%d: %d %d %d, not %d\n", n, x, i / SIZE, c[0], c[1], c[2],
                           want);
            }
        }
        say(wrong == 0, @"an instance for each face of a cube, whose number the fragment function reads");
    }
    printf(bad ? "%d BAD\n" : "all good\n", bad);
    return bad != 0;
}
