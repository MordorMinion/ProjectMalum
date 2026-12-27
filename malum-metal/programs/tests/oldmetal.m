/* oldmetal [LIBRARY.metallib]: inline assembly without text, which ANGLE has in every loop, and, if there is one, a library for an
 * old macOS: every program of it as a pipeline. SDL's, taken out of libSDL3.dylib, is for macOS 10.11.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "kernel void sum(device uint *a [[buffer(0)]], uint i [[thread_position_in_grid]]) {\n"
     "    uint s = 0, n = a[i];\n"
     "    while (n != 0) { __asm__(\"\"); s += n; n--; }\n"
     "    a[i] = s;\n"
     "}\n";
static int bad;
static void say(BOOL ok, NSString *what, NSError *e) {
    printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", what.UTF8String, ok || !e ? "" : ": ",
           ok || !e ? "" : e.localizedDescription.UTF8String);
    bad += !ok;
}
static void loop(id<MTLDevice> d) {
    NSError *e = nil;
    id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
    id<MTLFunction> f = [l newFunctionWithName:@"sum"];
    id<MTLComputePipelineState> p = f ? [d newComputePipelineStateWithFunction:f error:&e] : nil;
    say(p != nil, @"a loop with empty assembly is a pipeline", e);
    if (!p) return;
    id<MTLBuffer> b = [d newBufferWithLength:64 * 4 options:MTLResourceStorageModeShared];
    uint32_t *a = b.contents;
    for (uint32_t i = 0; i < 64; i++)
        a[i] = i;
    id<MTLCommandBuffer> c = [[d newCommandQueue] commandBuffer];
    id<MTLComputeCommandEncoder> x = [c computeCommandEncoder];
    [x setComputePipelineState:p];
    [x setBuffer:b offset:0 atIndex:0];
    [x dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(16, 1, 1)];
    [x endEncoding];
    [c commit];
    [c waitUntilCompleted];
    int wrong = 0;
    for (uint32_t i = 0; i < 64; i++)
        wrong += a[i] != i * (i + 1) / 2;
    say(wrong == 0 && !c.error, @"and counts", c.error);
}
/* what a function reads per vertex: Metal says which attributes, and any layout does here */
static MTLVertexDescriptor *vertices(id<MTLFunction> f) {
    MTLVertexDescriptor *v = [MTLVertexDescriptor vertexDescriptor];
    for (MTLVertexAttribute *a in f.vertexAttributes) {
        static const MTLVertexFormat of[] = {MTLVertexFormatFloat, MTLVertexFormatFloat2,
                                             MTLVertexFormatFloat3, MTLVertexFormatFloat4};
        const NSInteger n = (NSInteger)a.attributeType - MTLDataTypeFloat;
        v.attributes[a.attributeIndex].format = n >= 0 && n < 4 ? of[n] : MTLVertexFormatFloat4;
        v.attributes[a.attributeIndex].bufferIndex = 8;
        v.attributes[a.attributeIndex].offset = 16 * a.attributeIndex;
        v.layouts[8].stride = 256;
    }
    return v;
}
static void library(id<MTLDevice> d, NSString *path) {
    NSError *e = nil;
    id<MTLLibrary> l = [d newLibraryWithURL:[NSURL fileURLWithPath:path] error:&e];
    say(l != nil, path.lastPathComponent, e);
    id<MTLFunction> first = nil;
    for (NSString *name in l.functionNames) {
        id<MTLFunction> f = [l newFunctionWithName:name];
        if (!first && f.functionType == MTLFunctionTypeVertex) first = f;
    }
    for (NSString *name in l.functionNames) {
        id<MTLFunction> f = [l newFunctionWithName:name];
        e = nil;
        if (f.functionType == MTLFunctionTypeKernel) {
            say([d newComputePipelineStateWithFunction:f error:&e] != nil, name, e);
            continue;
        }
        MTLRenderPipelineDescriptor *r = [MTLRenderPipelineDescriptor new];
        r.vertexFunction = f.functionType == MTLFunctionTypeVertex ? f : first;
        r.fragmentFunction = f.functionType == MTLFunctionTypeFragment ? f : nil;
        r.vertexDescriptor = vertices(r.vertexFunction);
        r.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        say([d newRenderPipelineStateWithDescriptor:r error:&e] != nil, name, e);
    }
}
int main(int argc, char **argv) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        loop(d);
        if (argc > 1) library(d, @(argv[1]));
    }
    puts(bad ? "FAILED" : "all good");
    return bad != 0;
}
