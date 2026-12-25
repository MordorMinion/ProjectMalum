/* icb: indirect command buffers, encoded by the processor and by a kernel.
 *
 * SPDX-License-Identifier: MIT
 *
 * A picture of 8 by 8 squares of 8 pixels: every command draws one of them. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal; struct O{float4 p[[position]];float4 c[[flat]];}; "
    @"vertex O v(uint "
    @"i[[vertex_id]],uint n[[instance_id]],constant float4*r[[buffer(0)]]){ O o; float2 q=float2(i&1,i>>1); "
    @"o.p=float4(r[n].xy+q*0.25*float2(1,-1),0,1); o.c=float4(r[n].zw,0,1); return o; } fragment float4 f(O "
    @"i[[stage_in]],constant float4&a[[buffer(1)]]){ return i.c+a; }\n"
     "kernel void sum(device uint*o[[buffer(0)]],constant uint&k[[buffer(1)]],uint "
     "g[[thread_position_in_grid]]){ "
     "o[g]=g+k; }\n"
     "struct A{command_buffer cb[[id(0)]];render_pipeline_state p[[id(1)]];};\n"
     "kernel void enc(uint i[[thread_position_in_grid]],device A&a[[buffer(0)]],constant "
     "float4*r[[buffer(1)]],device "
     "ushort*x[[buffer(2)]],constant float4*add[[buffer(3)]]){ render_command c(a.cb,i); "
     "if(i%7==6){c.reset();return;} "
     "c.set_render_pipeline_state(a.p); c.set_vertex_buffer(r+i,0); c.set_fragment_buffer(add+(i&3),1); "
     "if(i&1) c.draw_indexed_primitives(primitive_type::triangle,6u,x+2,1u,0u,0u); "
     "else c.draw_primitives(primitive_type::triangle_strip,0u,4u,1u,0u); }\n"
     "struct B{command_buffer cb[[id(0)]];compute_pipeline_state p[[id(1)]];};\n"
     "kernel void enk(uint i[[thread_position_in_grid]],device B&a[[buffer(0)]],device "
     "uint*o[[buffer(1)]],constant "
     "uint*k[[buffer(2)]]){ compute_command c(a.cb,i); c.set_compute_pipeline_state(a.p); "
     "c.set_kernel_buffer(o+64*i,0); "
     "c.set_kernel_buffer(k+i,1); c.concurrent_dispatch_threads(uint3(50+i,1,1),uint3(16,1,1)); }";
enum { SIZE = 64, N = 64 };
static int bad;
static id<MTLDevice> d;
static id<MTLCommandQueue> q;
static id<MTLTexture> t;
static void expect(BOOL ok, const char *what) {
    if (ok) return;
    printf("FAIL %s\n", what);
    bad++;
}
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
}
/* One pass, cleared to blue, with `draw`; then every square against `want`: red and green times 255, or the clear */
static void pass(const char *what, void (^before)(id<MTLCommandBuffer>),
                 void (^draw)(id<MTLRenderCommandEncoder>), BOOL (^want)(int i, float *red, float *green)) {
    id<MTLCommandBuffer> c = [q commandBuffer];
    if (before) before(c);
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
    rp.colorAttachments[0].texture = t;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
    id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:rp];
    draw(r);
    [r endEncoding];
    [c commit];
    [c waitUntilCompleted];
    static uint8_t px[SIZE][SIZE][4];
    [t getBytes:px bytesPerRow:SIZE * 4 fromRegion:MTLRegionMake2D(0, 0, SIZE, SIZE) mipmapLevel:0];
    int wrong = 0, first = -1;
    for (int i = 0; i < N; i++) {
        float red = 0, green = 0;
        const BOOL drawn = want(i, &red, &green);
        const uint8_t *p = px[i / 8 * 8 + 4][i % 8 * 8 + 4];
        const BOOL ok = drawn ? fabsf(p[0] - red * 255) < 2 && fabsf(p[1] - green * 255) < 2 && p[2] == 0
                              : p[0] == 0 && p[1] == 0 && p[2] == 255;
        if (!ok && !wrong++) first = i;
    }
    if (wrong) {
        const uint8_t *p = px[first / 8 * 8 + 4][first % 8 * 8 + 4];
        printf("FAIL %s: %d of %d squares, the first is %d: %d %d %d\n", what, wrong, N, first, p[0], p[1],
               p[2]);
        bad++;
    }
}
int main(void) {
    @autoreleasepool {
        d = MTLCreateSystemDefaultDevice();
        q = [d newCommandQueue];
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [l newFunctionWithName:@"v"];
        pd.fragmentFunction = [l newFunctionWithName:@"f"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        pd.supportIndirectCommandBuffers = YES;
        id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:pd error:&e];
        id<MTLComputePipelineState> sum =
            [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"sum"] error:&e];
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:SIZE
                                                              height:SIZE
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget;
        t = [d newTextureWithDescriptor:td];
        /* where square i is and its colour; what is added to it; indices of the same square */
        id<MTLBuffer> rects = [d newBufferWithLength:N * 16 options:0], add = [d newBufferWithLength:64
                                                                                             options:0];
        for (int i = 0; i < N; i++) {
            float *r = (float *)rects.contents + 4 * i;
            r[0] = i % 8 * 0.25f - 1, r[1] = 1 - i / 8 * 0.25f, r[2] = i / 128.0f, r[3] = (N - i) / 128.0f;
        }
        for (int i = 0; i < 4; i++)
            ((float *)add.contents)[4 * i] = i / 8.0f;
        const uint16_t x[] = {9, 9, 0, 1, 2, 2, 1, 3};
        id<MTLBuffer> index = [d newBufferWithBytes:x length:sizeof x options:0];

        MTLIndirectCommandBufferDescriptor *id0 = [MTLIndirectCommandBufferDescriptor new];
        id0.commandTypes = MTLIndirectCommandTypeDraw | MTLIndirectCommandTypeDrawIndexed;
        id0.maxVertexBufferBindCount = 1;
        id0.maxFragmentBufferBindCount = 2;
        id<MTLIndirectCommandBuffer> icb = [d newIndirectCommandBufferWithDescriptor:id0
                                                                     maxCommandCount:N
                                                                             options:0];
        if (!p || !sum || !icb) {
            printf("FAIL no pipeline or no indirect command buffer: %s\n",
                   e.localizedDescription.UTF8String ?: "");
            return 1;
        }
        expect(icb.size == N, "its size");
        expect_all(icb, "MTLIndirectCommandBuffer");
        expect_all(icb, "MTLResource");
        expect_all([icb indirectRenderCommandAtIndex:0], "MTLIndirectRenderCommand");
        expect_all([icb indirectComputeCommandAtIndex:0], "MTLIndirectComputeCommand");

        for (int i = 0; i < N; i++) {
            id<MTLIndirectRenderCommand> c = [icb indirectRenderCommandAtIndex:i];
            [c setRenderPipelineState:p];
            [c setVertexBuffer:rects offset:i * 16 atIndex:0];
            [c setFragmentBuffer:add offset:(i & 3) * 16 atIndex:1];
            if (i & 1)
                [c drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                              indexCount:6
                               indexType:MTLIndexTypeUInt16
                             indexBuffer:index
                       indexBufferOffset:4
                           instanceCount:1
                              baseVertex:0
                            baseInstance:0];
            else
                [c drawPrimitives:MTLPrimitiveTypeTriangleStrip
                      vertexStart:0
                      vertexCount:4
                    instanceCount:1
                     baseInstance:0];
        }
        BOOL (^all)(int, float *, float *) = ^BOOL(int i, float *red, float *green) {
          *red = i / 128.0f + (i & 3) / 8.0f, *green = (N - i) / 128.0f;
          return YES;
        };
        pass(
            "all commands", nil,
            ^(id<MTLRenderCommandEncoder> r) {
              [r executeCommandsInBuffer:icb withRange:NSMakeRange(0, N)];
            },
            all);
        const MTLIndirectCommandBufferExecutionRange some = {10, 20};
        id<MTLBuffer> range = [d newBufferWithLength:64 options:0];
        memcpy((char *)range.contents + 16, &some, sizeof some);
        pass(
            "a range out of a buffer", nil,
            ^(id<MTLRenderCommandEncoder> r) {
              [r executeCommandsInBuffer:icb indirectBuffer:range indirectBufferOffset:16];
            },
            ^BOOL(int i, float *red, float *green) {
              return all(i, red, green) && i >= 10 && i < 30;
            });
        [icb resetWithRange:NSMakeRange(5, 3)];
        id<MTLIndirectCommandBuffer> other = [d newIndirectCommandBufferWithDescriptor:id0
                                                                       maxCommandCount:N
                                                                               options:0];
        pass(
            "some reset, some copied",
            ^(id<MTLCommandBuffer> c) {
              id<MTLBlitCommandEncoder> b = [c blitCommandEncoder];
              [b resetCommandsInBuffer:icb withRange:NSMakeRange(20, 4)];
              [b copyIndirectCommandBuffer:icb
                               sourceRange:NSMakeRange(0, 32)
                               destination:other
                          destinationIndex:0];
              [b optimizeIndirectCommandBuffer:other withRange:NSMakeRange(0, N)];
              [b endEncoding];
            },
            ^(id<MTLRenderCommandEncoder> r) {
              [r executeCommandsInBuffer:other withRange:NSMakeRange(0, N)];
            },
            ^BOOL(int i, float *red, float *green) {
              return all(i, red, green) && i < 32 && (i < 5 || i > 7) && (i < 20 || i > 23);
            });
        /* only the draws are the commands' own */
        id0.inheritBuffers = id0.inheritPipelineState = YES;
        id<MTLIndirectCommandBuffer> plain = [d newIndirectCommandBufferWithDescriptor:id0
                                                                       maxCommandCount:4
                                                                               options:0];
        for (int i = 0; i < 4; i++)
            [[plain indirectRenderCommandAtIndex:i] drawPrimitives:MTLPrimitiveTypeTriangleStrip
                                                       vertexStart:0
                                                       vertexCount:4
                                                     instanceCount:5
                                                      baseInstance:i * 16];
        pass(
            "pipeline and buffers of the encoder", nil,
            ^(id<MTLRenderCommandEncoder> r) {
              [r setRenderPipelineState:p];
              [r setVertexBuffer:rects offset:0 atIndex:0];
              [r setFragmentBuffer:add offset:16 atIndex:1];
              [r executeCommandsInBuffer:plain withRange:NSMakeRange(0, 4)];
            },
            ^BOOL(int i, float *red, float *green) {
              all(i, red, green);
              *red = i / 128.0f + 1 / 8.0f;
              return i % 16 < 5;
            });
        pass(
            "no command at all", nil,
            ^(id<MTLRenderCommandEncoder> r) {
              [r executeCommandsInBuffer:other withRange:NSMakeRange(40, 8)];
            },
            ^BOOL(int i, float *red, float *green) {
              return NO;
            });

        /* and compute */
        MTLIndirectCommandBufferDescriptor *cd = [MTLIndirectCommandBufferDescriptor new];
        cd.commandTypes =
            MTLIndirectCommandTypeConcurrentDispatch | MTLIndirectCommandTypeConcurrentDispatchThreads;
        cd.maxKernelBufferBindCount = 2;
        for (int gpu = 0; gpu < 2; gpu++) {
            id<MTLIndirectCommandBuffer> k = [d newIndirectCommandBufferWithDescriptor:cd
                                                                       maxCommandCount:8
                                                                               options:0];
            id<MTLBuffer> out = [d newBufferWithLength:8 * 256 options:0], base = [d newBufferWithLength:64
                                                                                                 options:0];
            for (int i = 0; i < 8; i++)
                ((uint32_t *)base.contents)[i] = 1000 * i;
            id<MTLCommandBuffer> c = [q commandBuffer];
            if (gpu) {
                id<MTLFunction> f = [l newFunctionWithName:@"enk"];
                id<MTLComputePipelineState> enk = [d newComputePipelineStateWithFunction:f error:&e];
                id<MTLArgumentEncoder> a = [f newArgumentEncoderWithBufferIndex:0];
                id<MTLBuffer> set = [d newBufferWithLength:a.encodedLength options:0];
                [a setArgumentBuffer:set offset:0];
                [a setIndirectCommandBuffer:k atIndex:0];
                [a setComputePipelineState:sum atIndex:1];
                if (!enk) {
                    printf("FAIL no kernel that encodes dispatches: %s\n",
                           e.localizedDescription.UTF8String ?: "");
                    bad++;
                    break;
                }
                id<MTLComputeCommandEncoder> n = [c computeCommandEncoder];
                [n setComputePipelineState:enk];
                [n setBuffer:set offset:0 atIndex:0];
                [n setBuffer:out offset:0 atIndex:1];
                [n setBuffer:base offset:0 atIndex:2];
                [n useResource:k usage:MTLResourceUsageWrite];
                [n dispatchThreads:MTLSizeMake(8, 1, 1) threadsPerThreadgroup:MTLSizeMake(8, 1, 1)];
                [n endEncoding];
            } else
                for (int i = 0; i < 8; i++) {
                    id<MTLIndirectComputeCommand> m = [k indirectComputeCommandAtIndex:i];
                    [m setComputePipelineState:sum];
                    [m setKernelBuffer:out offset:i * 256 atIndex:0];
                    [m setKernelBuffer:base offset:i * 4 atIndex:1];
                    [m concurrentDispatchThreads:MTLSizeMake(50 + i, 1, 1)
                           threadsPerThreadgroup:MTLSizeMake(16, 1, 1)];
                }
            id<MTLComputeCommandEncoder> n = [c computeCommandEncoder];
            [n executeCommandsInBuffer:k withRange:NSMakeRange(0, 8)];
            [n endEncoding];
            [c commit];
            [c waitUntilCompleted];
            const uint32_t *o = out.contents;
            for (int i = 0; i < 8 * 64; i++) {
                const uint32_t want = i % 64 < 50 + i / 64 ? i % 64 + 1000 * (i / 64) : 0;
                if (o[i] != want) {
                    printf("FAIL dispatches encoded by the %s: %u for %u at %d\n", gpu ? "GPU" : "processor",
                           o[i], want, i);
                    bad++;
                    break;
                }
            }
        }

        /* the draws once more, encoded by a kernel, twice with other colours each time */
        id<MTLFunction> f = [l newFunctionWithName:@"enc"];
        id<MTLComputePipelineState> enc = [d newComputePipelineStateWithFunction:f error:&e];
        if (!enc) {
            printf("FAIL no kernel that encodes draws: %s\n", e.localizedDescription.UTF8String ?: "");
            bad++;
        } else {
            id0.inheritBuffers = id0.inheritPipelineState = NO;
            id<MTLIndirectCommandBuffer> g = [d newIndirectCommandBufferWithDescriptor:id0
                                                                       maxCommandCount:N
                                                                               options:0];
            id<MTLArgumentEncoder> a = [f newArgumentEncoderWithBufferIndex:0];
            id<MTLBuffer> set = [d newBufferWithLength:a.encodedLength options:0];
            [a setArgumentBuffer:set offset:0];
            [a setIndirectCommandBuffer:g atIndex:0];
            [a setRenderPipelineState:p atIndex:1];
            for (int round = 0; round < 2; round++) {
                id<MTLBuffer> more = [d newBufferWithLength:128 options:0];
                for (int i = 0; i < 4; i++)
                    ((float *)more.contents)[4 * i + 16] = (round ? 3 - i : i) / 8.0f;
                pass(
                    round ? "encoded by the GPU again" : "encoded by the GPU",
                    ^(id<MTLCommandBuffer> c) {
                      id<MTLComputeCommandEncoder> n = [c computeCommandEncoder];
                      [n setComputePipelineState:enc];
                      [n setBuffer:set offset:0 atIndex:0];
                      [n setBuffer:rects offset:0 atIndex:1];
                      [n setBuffer:index offset:0 atIndex:2];
                      [n setBuffer:more offset:64 atIndex:3];
                      [n useResource:g usage:MTLResourceUsageWrite];
                      [n dispatchThreads:MTLSizeMake(N, 1, 1) threadsPerThreadgroup:MTLSizeMake(16, 1, 1)];
                      [n endEncoding];
                    },
                    ^(id<MTLRenderCommandEncoder> r) {
                      [r executeCommandsInBuffer:g withRange:NSMakeRange(0, N)];
                    },
                    ^BOOL(int i, float *red, float *green) {
                      all(i, red, green);
                      *red = i / 128.0f + (round ? 3 - (i & 3) : i & 3) / 8.0f;
                      return i % 7 != 6;
                    });
            }
        }
        printf("%s\n", bad ? "FAIL" : "all good");
        return bad ? 1 : 0;
    }
}
