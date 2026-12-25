/* series: dispatches of one encoder, each of which reads what the one before it has written: buffers, textures through the
 * texture unit, threadgroup memory of different sizes, and draws after them.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     /* a[i] = b[i+1] + n: only right when all of the last one is done */
     "kernel void shift(device const uint*b[[buffer(0)]],device uint*a[[buffer(1)]],constant "
     "uint&n[[buffer(2)]],"
     " uint i[[thread_position_in_grid]]){ a[i]=b[(i+1)&4095]+n; }\n"
     "kernel void mark(device atomic_uint*a[[buffer(0)]],constant uint&n[[buffer(1)]],"
     " uint i[[thread_position_in_grid]]){ atomic_fetch_add_explicit(&a[i],n*1000+i+1,memory_order_relaxed); "
     "}\n"
     /* the sum of a group, through threadgroup memory */
     "kernel void sum(device const uint*b[[buffer(0)]],device uint*a[[buffer(1)]],constant "
     "uint&n[[buffer(2)]],"
     " threadgroup uint*t[[threadgroup(0)]],uint i[[thread_position_in_grid]],"
     " uint l[[thread_position_in_threadgroup]],uint g[[threads_per_threadgroup]]){"
     " t[l]=b[i]; threadgroup_barrier(mem_flags::mem_threadgroup); uint s=0;"
     " for(uint k=0;k<g;k++) s+=t[k]; a[i]=s*3+l*n; }\n"
     /* more private memory than there are registers */
     "kernel void stack(device const uint*b[[buffer(0)]],device uint*a[[buffer(1)]],constant "
     "uint&n[[buffer(2)]],"
     " uint i[[thread_position_in_grid]]){ uint m[200]; for(uint k=0;k<200;k++) m[k]=b[(i+k)&4095]^k;"
     " uint s=0; for(uint k=0;k<200;k++) s+=m[(s+k*7+n)%200]; a[i]=s; }\n"
     "constexpr sampler near(coord::pixel,filter::nearest,address::clamp_to_edge);\n"
     "kernel void image(texture2d<float> f[[texture(0)]],texture2d<float,access::write> t[[texture(1)]],"
     " uint2 p[[thread_position_in_grid]]){"
     " float4 c=f.sample(near,float2((p.x+1)&63,p.y)+.5); t.write(float4(c.g,c.b,c.r,c.a+1),p); }\n"
     "struct V{float4 p[[position]];};\n"
     "vertex V v(uint i[[vertex_id]]){ V o; o.p=float4(i==1?3:-1,i==2?3:-1,0,1); return o; }\n"
     "fragment float4 f(V i[[stage_in]],texture2d<float> t[[texture(0)]]){ return t.read(uint2(i.p.xy)); }";
enum { N = 4096, SIDE = 64 };
static id<MTLDevice> d;
static id<MTLLibrary> lib;
static id<MTLComputePipelineState> kernel(NSString *name) {
    NSError *e = nil;
    id<MTLComputePipelineState> p = [d newComputePipelineStateWithFunction:[lib newFunctionWithName:name]
                                                                     error:&e];
    if (!p) printf("FAIL %s: %s\n", name.UTF8String, e.localizedDescription.UTF8String);
    return p;
}
/* What the kernels do, on the CPU */
static void model(int kind, const uint32_t *b, uint32_t *a, uint32_t n, unsigned group) {
    for (uint32_t i = 0; i < N; i++) {
        if (kind == 0) {
            a[i] = b[(i + 1) & (N - 1)] + n;
        } else if (kind == 1) {
            uint32_t s = 0;
            for (unsigned k = 0; k < group; k++)
                s += b[i / group * group + k];
            a[i] = s * 3 + i % group * n;
        } else {
            uint32_t m[200], s = 0;
            for (uint32_t k = 0; k < 200; k++)
                m[k] = b[(i + k) & (N - 1)] ^ k;
            for (uint32_t k = 0; k < 200; k++)
                s += m[(s + k * 7 + n) % 200];
            a[i] = s;
        }
    }
}
int main(void) {
    @autoreleasepool {
        NSError *e = nil;
        int bad = 0;
        d = MTLCreateSystemDefaultDevice();
        lib = [d newLibraryWithSource:src options:nil error:&e];
        if (!lib) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        id<MTLCommandQueue> q = [d newCommandQueue];
        id<MTLComputePipelineState> p[3] = {kernel(@"shift"), kernel(@"sum"), kernel(@"stack")},
                                    image = kernel(@"image");
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
        rd.vertexFunction = [lib newFunctionWithName:@"v"];
        rd.fragmentFunction = [lib newFunctionWithName:@"f"];
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
        id<MTLRenderPipelineState> draw = [d newRenderPipelineStateWithDescriptor:rd error:&e];
        if (!p[0] || !p[1] || !p[2] || !image || !draw) return puts("BAD"), 1;

        id<MTLBuffer> two[2] = {[d newBufferWithLength:N * 4 options:0], [d newBufferWithLength:N * 4
                                                                                        options:0]};
        static uint32_t want[2][N];
        for (int kinds = 1; kinds <= 3; kinds++) { /* only shifts; with groups; with a stack */
            for (uint32_t i = 0; i < N; i++)
                ((uint32_t *)two[0].contents)[i] = want[0][i] = i * 2654435761u;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> x = [cb computeCommandEncoder];
            const uint32_t jobs = 200;
            for (uint32_t k = 0; k < jobs; k++) {
                const int kind = (int)(k * k % (uint32_t)kinds);
                const unsigned group = kind == 1 ? 8u << k % 4 : 64u;
                [x setComputePipelineState:p[kind]];
                [x setBuffer:two[k % 2] offset:0 atIndex:0];
                [x setBuffer:two[(k + 1) % 2] offset:0 atIndex:1];
                [x setBytes:&k length:4 atIndex:2];
                if (kind == 1) [x setThreadgroupMemoryLength:(group * 4 + 15) & ~15u atIndex:0];
                [x dispatchThreads:MTLSizeMake(N, 1, 1) threadsPerThreadgroup:MTLSizeMake(group, 1, 1)];
                model(kind, want[k % 2], want[(k + 1) % 2], k, group);
            }
            [x endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            unsigned wrong = 0;
            for (uint32_t i = 0; i < N; i++)
                wrong += ((uint32_t *)two[jobs % 2].contents)[i] != want[jobs % 2][i];
            if (wrong || cb.error)
                printf("FAIL %d kinds of kernels: %u of %d wrong, %s\n", kinds, wrong, N,
                       cb.error.localizedDescription.UTF8String ?: "no error"),
                    bad++;
        }

        /* every number of threads up to 300 in one group, in one group of all or in groups of 64, one after the other into
         * the same buffer: only those threads run, each once */
        id<MTLComputePipelineState> mark = kernel(@"mark");
        id<MTLBuffer> marks = [d newBufferWithLength:304 * 300 * 4 options:0];
        for (int way = 0; way < 2 && mark; way++) {
            memset(marks.contents, 0, marks.length);
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLComputeCommandEncoder> x = [cb computeCommandEncoder];
            [x setComputePipelineState:mark];
            for (uint32_t n = 1; n <= 300; n++) {
                [x setBuffer:marks offset:(n - 1) * 304 * 4 atIndex:0];
                [x setBytes:&n length:4 atIndex:1];
                if (way == 0)
                    [x dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(n, 1, 1)];
                else
                    [x dispatchThreads:MTLSizeMake(n, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            }
            [x endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            unsigned bad_counts = 0, first = 0;
            for (uint32_t n = 1; n <= 300; n++) {
                bool right = true;
                for (uint32_t i = 0; i < 304; i++)
                    right &=
                        ((uint32_t *)marks.contents)[(n - 1) * 304 + i] == (i < n ? n * 1000 + i + 1 : 0);
                if (!right && !bad_counts++) first = n;
            }
            if (bad_counts)
                printf("FAIL way %d: %u numbers of threads are wrong, the first is %u\n", way, bad_counts,
                       first),
                    bad++;
        }

        /* textures back and forth, then drawn; the next encoder goes on */
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                               width:SIDE
                                                              height:SIDE
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
        id<MTLTexture> t[2] = {[d newTextureWithDescriptor:td], [d newTextureWithDescriptor:td]},
                       target = [d newTextureWithDescriptor:td];
        static float in[SIDE][SIDE][4], out[SIDE][SIDE][4];
        for (int y = 0; y < SIDE; y++)
            for (int i = 0; i < SIDE; i++)
                for (int c = 0; c < 4; c++)
                    in[y][i][c] = c == 3 ? 0 : (float)(y * 1000 + i * 10 + c);
        [t[0] replaceRegion:MTLRegionMake2D(0, 0, SIDE, SIDE)
                mipmapLevel:0
                  withBytes:in
                bytesPerRow:SIDE * 16];
        id<MTLCommandBuffer> cb = [q commandBuffer];
        int steps = 0;
        for (int part = 0; part < 3; part++) {
            id<MTLComputeCommandEncoder> x = [cb computeCommandEncoder];
            [x setComputePipelineState:image];
            for (int k = 0; k < 31; k++, steps++) {
                [x setTexture:t[steps % 2] atIndex:0];
                [x setTexture:t[(steps + 1) % 2] atIndex:1];
                [x dispatchThreads:MTLSizeMake(SIDE, SIDE, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
            }
            [x endEncoding];
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
            pass.colorAttachments[0].texture = target;
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:pass];
            [r setRenderPipelineState:draw];
            [r setFragmentTexture:t[steps % 2] atIndex:0];
            [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [r endEncoding];
        }
        [cb commit];
        [cb waitUntilCompleted];
        [target getBytes:out
             bytesPerRow:SIDE * 16
              fromRegion:MTLRegionMake2D(0, 0, SIDE, SIDE)
             mipmapLevel:0];
        unsigned wrong = 0;
        for (int y = 0; y < SIDE; y++)
            for (int i = 0; i < SIDE; i++)
                for (int c = 0; c < 4; c++)
                    wrong +=
                        out[y][i][c] != (c == 3 ? (float)steps : in[y][(i + steps) % SIDE][(c + steps) % 3]);
        if (wrong || cb.error)
            printf("FAIL textures: %u of %d wrong, %s\n", wrong, SIDE * SIDE * 4,
                   cb.error.localizedDescription.UTF8String ?: "no error"),
                bad++;

        /* and how long small ones take */
        const uint32_t zero = 0;
        cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> x = [cb computeCommandEncoder];
        [x setComputePipelineState:p[0]];
        [x setBytes:&zero length:4 atIndex:2];
        for (int k = 0; k < 2000; k++) {
            [x setBuffer:two[k % 2] offset:0 atIndex:0];
            [x setBuffer:two[(k + 1) % 2] offset:0 atIndex:1];
            [x dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        }
        [x endEncoding];
        const double begin = CFAbsoluteTimeGetCurrent();
        [cb commit];
        [cb waitUntilCompleted];
        printf("2000 small dispatches in one encoder: %.1f ms\n",
               (CFAbsoluteTimeGetCurrent() - begin) * 1000);
        puts(bad ? "BAD" : "all good");
        return bad != 0;
    }
}
