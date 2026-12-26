/* kernels: threads that do not fill their threadgroups and meet at barriers, texture buffers, and what Metal's reflection says
 * about a pipeline.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     /* each thread tells its group its number, and then adds up what the others said */
     "kernel void meet(device uint*o[[buffer(0)]],threadgroup uint*t[[threadgroup(0)]],uint "
     "g[[thread_position_in_grid]],uint "
     "l[[thread_position_in_threadgroup]],uint n[[threads_per_threadgroup]]){ t[l]=g+1; "
     "threadgroup_barrier(mem_flags::mem_threadgroup); uint s=0; for(uint i=0;i<n;i++) s+=t[i]; "
     "threadgroup_barrier(mem_flags::mem_threadgroup); if(l==0) t[0]=s; "
     "threadgroup_barrier(mem_flags::mem_threadgroup); "
     "o[g]=t[0]+l*1000; }\n"
     /* only one variant uses its first threadgroup buffer */
     "constant bool both[[function_constant(0)]];\n"
     "kernel void variant(device uint*o[[buffer(0)]],threadgroup uint*t[[threadgroup(0)]],threadgroup "
     "uint*u[[threadgroup(1)]],uint g[[thread_position_in_grid]],uint "
     "l[[thread_position_in_threadgroup]],uint "
     "n[[threads_per_threadgroup]]){ u[l]=g; if(both) t[l]=g; "
     "threadgroup_barrier(mem_flags::mem_threadgroup); "
     "o[g]=u[n-1-l]+(both?t[n-1-l]:0u); }\n"
     "kernel void texels(texture_buffer<float> from[[texture(0)]],texture_buffer<uint,access::write> "
     "to[[texture(1)]],uint "
     "g[[thread_position_in_grid]]){ to.write(uint4(from.read(g)*255+.5),g); if(g==0) "
     "to.write(uint4(from.get_width()),63u); }\n"
     "struct U{ float4x4 m; float k; }; struct V{ float4 at[[position]]; float2 uv; };\n"
     "vertex V v(uint i[[vertex_id]],constant U&u[[buffer(3)]],device const float2*p[[buffer(1)]]){ return "
     "{u.m*float4(p[i],0,1),p[i]*u.k}; }\n"
     "fragment float4 f(V i[[stage_in]],texture2d<float> a[[texture(2)]],depth2d<float> "
     "d[[texture(0)]],sampler s[[sampler(1)]],"
     "constant float4&tint[[buffer(0)]]){ return a.sample(s,i.uv)*tint+d.sample(s,i.uv); }";
static int bad;
static void say(BOOL ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    bad += !ok;
}
static BOOL has(NSArray *arguments, NSString *name, MTLArgumentType type, NSUInteger index) {
    for (MTLArgument *a in arguments)
        if ([a.name isEqualToString:name]) return a.type == type && a.index == index && a.active;
    return NO;
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        NSError *e = nil;
        id<MTLLibrary> lib = [d newLibraryWithSource:src options:nil error:&e];
        if (!lib) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;

        MTLComputePipelineReflection *told = nil;
        id<MTLComputePipelineState> p =
            [d newComputePipelineStateWithFunction:[lib newFunctionWithName:@"meet"]
                                           options:MTLPipelineOptionArgumentInfo
                                        reflection:&told
                                             error:&e];
        id<MTLBuffer> out = [d newBufferWithLength:4096 options:0];
        /* the same kernel with several sizes, there and back, as it is kept compiled for the last of them */
        static const int threads[] = {64, 37, 16, 5, 100, 37, 64};
        BOOL ok = p != nil;
        for (int k = 0; ok && k < 7; k++) {
            enum { GROUP = 16 };
            id<MTLCommandBuffer> c = [q commandBuffer];
            id<MTLComputeCommandEncoder> x = [c computeCommandEncoder];
            memset(out.contents, 0xaa, out.length);
            [x setComputePipelineState:p];
            [x setBuffer:out offset:0 atIndex:0];
            [x setThreadgroupMemoryLength:GROUP * 4 atIndex:0];
            [x dispatchThreads:MTLSizeMake(threads[k], 1, 1) threadsPerThreadgroup:MTLSizeMake(GROUP, 1, 1)];
            [x endEncoding];
            [c commit];
            [c waitUntilCompleted];
            const uint32_t *o = out.contents;
            for (int i = 0; ok && i <= threads[k]; i++) {
                const int first = i / GROUP * GROUP, last = MIN(first + GROUP, threads[k]);
                uint32_t want = 1000 * (i - first);
                for (int j = first; j < last; j++)
                    want += j + 1;
                if (i == threads[k]) want = 0xaaaaaaaa;
                if (o[i] != want)
                    printf("     %d threads, number %d: %u, not %u\n", threads[k], i, o[i], want), ok = NO;
            }
        }
        say(ok, "threads that do not fill their groups meet at barriers");
        say(has(told.arguments, @"o", MTLArgumentTypeBuffer, 0) &&
                has(told.arguments, @"t", MTLArgumentTypeThreadgroupMemory, 0),
            "reflection of the kernel");

        ok = YES;
        for (int both = 0; both < 2; both++) {
            const bool value = both;
            MTLFunctionConstantValues *constants = [MTLFunctionConstantValues new];
            [constants setConstantValue:&value type:MTLDataTypeBool atIndex:0];
            id<MTLFunction> f = [lib newFunctionWithName:@"variant" constantValues:constants error:&e];
            p = f ? [d newComputePipelineStateWithFunction:f error:&e] : nil;
            if (!p) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
            id<MTLCommandBuffer> c = [q commandBuffer];
            id<MTLComputeCommandEncoder> x = [c computeCommandEncoder];
            memset(out.contents, 0xaa, out.length);
            [x setComputePipelineState:p];
            [x setBuffer:out offset:0 atIndex:0];
            /* Metal wants a length for what a kernel uses, not for what it could */
            if (both) [x setThreadgroupMemoryLength:64 atIndex:0];
            [x setThreadgroupMemoryLength:64 atIndex:1];
            [x dispatchThreads:MTLSizeMake(256, 1, 1) threadsPerThreadgroup:MTLSizeMake(16, 1, 1)];
            [x endEncoding];
            [c commit];
            [c waitUntilCompleted];
            for (uint32_t i = 0; i < 256; i++)
                ok &= ((uint32_t *)out.contents)[i] == (i / 16 * 16 + 15 - i % 16) * (both + 1);
        }
        say(ok, "a kernel that does not use all of its threadgroup buffers");

        id<MTLBuffer> from = [d newBufferWithLength:1024 options:0], to = [d newBufferWithLength:1024
                                                                                         options:0];
        for (int i = 0; i < 1024; i++)
            ((uint8_t *)from.contents)[i] = (uint8_t)(i * 7);
        memset(to.contents, 0, 1024);
        const NSUInteger align = [d minimumTextureBufferAlignmentForPixelFormat:MTLPixelFormatRGBA8Unorm];
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                   width:60
                                                         resourceOptions:0
                                                                   usage:MTLTextureUsageShaderRead];
        id<MTLTexture> a = [from newTextureWithDescriptor:td offset:align bytesPerRow:240];
        td.pixelFormat = MTLPixelFormatRGBA32Uint, td.width = 64, td.usage = MTLTextureUsageShaderWrite;
        id<MTLTexture> b = [to newTextureWithDescriptor:td offset:0 bytesPerRow:1024];
        p = [d newComputePipelineStateWithFunction:[lib newFunctionWithName:@"texels"] error:&e];
        ok = p && a && b && a.buffer == from && a.bufferOffset == align;
        if (ok) {
            id<MTLCommandBuffer> c = [q commandBuffer];
            id<MTLComputeCommandEncoder> x = [c computeCommandEncoder];
            [x setComputePipelineState:p];
            [x setTexture:a atIndex:0];
            [x setTexture:b atIndex:1];
            [x dispatchThreads:MTLSizeMake(60, 1, 1) threadsPerThreadgroup:MTLSizeMake(4, 1, 1)];
            [x endEncoding];
            [c commit];
            [c waitUntilCompleted];
            for (int i = 0; i < 240; i++)
                ok &= ((uint32_t *)to.contents)[i] == ((uint8_t *)from.contents)[align + i];
            ok &= ((uint32_t *)to.contents)[252] == 60;
        }
        say(ok, "a texture buffer read, another one written, and its width");

        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        MTLRenderPipelineReflection *r = nil;
        pd.vertexFunction = [lib newFunctionWithName:@"v"];
        pd.fragmentFunction = [lib newFunctionWithName:@"f"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        id<MTLRenderPipelineState> rp = [d newRenderPipelineStateWithDescriptor:pd
                                                                        options:MTLPipelineOptionArgumentInfo
                                                                     reflection:&r
                                                                          error:&e];
        ok = rp && has(r.vertexArguments, @"u", MTLArgumentTypeBuffer, 3) &&
             has(r.vertexArguments, @"p", MTLArgumentTypeBuffer, 1) && r.vertexArguments.count == 2 &&
             r.fragmentArguments.count == 4 && has(r.fragmentArguments, @"a", MTLArgumentTypeTexture, 2) &&
             has(r.fragmentArguments, @"d", MTLArgumentTypeTexture, 0) &&
             has(r.fragmentArguments, @"s", MTLArgumentTypeSampler, 1) &&
             has(r.fragmentArguments, @"tint", MTLArgumentTypeBuffer, 0);
        for (MTLArgument *x in r.fragmentArguments) {
            if ([x.name isEqualToString:@"a"]) ok &= x.textureType == MTLTextureType2D && !x.isDepthTexture;
            if ([x.name isEqualToString:@"d"]) ok &= x.isDepthTexture;
            if ([x.name isEqualToString:@"tint"])
                ok &= x.bufferDataType == MTLDataTypeFloat4 && x.bufferDataSize == 16;
        }
        if (!ok) NSLog(@"%@\n%@", r.vertexArguments, r.fragmentArguments);
        say(ok, "reflection of a render pipeline");
        puts(bad ? "BAD" : "all good");
        return bad != 0;
    }
}
