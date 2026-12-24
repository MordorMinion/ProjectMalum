/* mtltest2: what programs use beyond the basics.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurface.h>
static int bad;
static double now(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
}
#define OK(c, ...)                                                                                           \
    do {                                                                                                     \
        if (c)                                                                                               \
            printf("ok   ");                                                                                 \
        else {                                                                                               \
            printf("FAIL ");                                                                                 \
            bad++;                                                                                           \
        }                                                                                                    \
        printf(__VA_ARGS__);                                                                                 \
        printf("\n");                                                                                        \
        fflush(stdout);                                                                                      \
    } while (0)
static id<MTLDevice> d;
static id<MTLCommandQueue> q;
static id<MTLLibrary> l;
static id<MTLTexture> tex(MTLPixelFormat f, int w, int h, int samples, BOOL mips, MTLStorageMode sm) {
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f
                                                                                 width:w
                                                                                height:h
                                                                             mipmapped:mips];
    t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    t.storageMode = sm;
    if (samples > 1) {
        t.textureType = MTLTextureType2DMultisample;
        t.sampleCount = samples;
    }
    return [d newTextureWithDescriptor:t];
}
static id<MTLRenderPipelineState> mkpipe(NSString *v, NSString *f, MTLPixelFormat c, MTLPixelFormat z,
                                         int samples, BOOL blend) {
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [l newFunctionWithName:v];
    p.fragmentFunction = [l newFunctionWithName:f];
    p.colorAttachments[0].pixelFormat = c;
    p.depthAttachmentPixelFormat = z;
    p.rasterSampleCount = samples;
    if (blend) {
        p.colorAttachments[0].blendingEnabled = YES;
        p.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
        p.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    }
    NSError *e = nil;
    id r = [d newRenderPipelineStateWithDescriptor:p error:&e];
    if (!r) printf("     pipeline %s: %s\n", f.UTF8String, e.localizedDescription.UTF8String);
    return r;
}
static MTLRenderPassDescriptor *pass(id<MTLTexture> t, double r, double g, double b) {
    MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor new];
    p.colorAttachments[0].texture = t;
    p.colorAttachments[0].loadAction = MTLLoadActionClear;
    p.colorAttachments[0].storeAction = MTLStoreActionStore;
    p.colorAttachments[0].clearColor = MTLClearColorMake(r, g, b, 1);
    return p;
}
static uint32_t px(id<MTLTexture> t, int x, int y, int level) {
    uint32_t v = 0;
    [t getBytes:&v bytesPerRow:4 fromRegion:MTLRegionMake2D(x, y, 1, 1) mipmapLevel:level];
    return v;
}
typedef void (^Draw)(id<MTLRenderCommandEncoder>);
static NSError *run(MTLRenderPassDescriptor *p, Draw f) {
    id<MTLCommandBuffer> m = [q commandBuffer];
    id<MTLRenderCommandEncoder> x = [m renderCommandEncoderWithDescriptor:p];
    f(x);
    [x endEncoding];
    [m commit];
    [m waitUntilCompleted];
    return m.error;
}
int main(void) {
    NSError *e = nil;
    @autoreleasepool {
        d = MTLCreateSystemDefaultDevice();
        OK(d, "device");
        if (!d) return 1;
        NSString *src =
            @"#include <metal_stdlib>\nusing namespace metal; struct V{float4 p[[position]];float2 t;float4 "
            @"c;}; vertex V vq(uint i[[vertex_id]],constant float4&r[[buffer(0)]],constant "
            @"float4&k[[buffer(1)]]){V o;float2 "
            @"u=float2(i&1,i>>1);o.p=float4(r.x+u.x*r.z,r.y+u.y*r.w,k.w,1);o.t=float2(u.x,1-u.y);o.c=float4("
            @"k.xyz,1);return o;} fragment float4 fc(V i[[stage_in]]){return i.c;} fragment float4 fh(V "
            @"i[[stage_in]]){return float4(i.c.xyz,.5);} fragment float4 fl(V "
            @"i[[stage_in]],texture2d<float>x[[texture(0)]],constant float&lod[[buffer(0)]]){constexpr "
            @"sampler s(filter::linear,mip_filter::nearest);return x.sample(s,i.t,level(lod));} vertex V "
            @"vt(uint i[[vertex_id]],texture2d<float>x[[texture(0)]]){V o;float2 "
            @"u=float2(i&1,i>>1);o.p=float4(u*2-1,0,1);o.t=u;o.c=x.read(uint2(0,0));return o;} kernel void "
            @"inv(texture2d<float,access::read>a[[texture(0)]],texture2d<float,access::write>b[[texture(1)]],"
            @"uint2 p[[thread_position_in_grid]]){float4 c=a.read(p);b.write(float4(1-c.xyz,1),p);}"
             " struct A{texture2d<float> t[2];sampler s;device float*o;}; fragment float4 fa(V "
             "i[[stage_in]],device A&a[[buffer(0)]]){return a.t[1].sample(a.s,i.t);} struct I{float2 "
             "p[[attribute(0)]];float4 c[[attribute(1)]];}; vertex V vi(I i[[stage_in]],uint "
             "n[[instance_id]]){V o;o.p=float4(i.p+float2(n,0),0,1);o.c=i.c;o.t=0;return o;} kernel void "
             "ato(device atomic_uint*a[[buffer(0)]],uint "
             "p[[thread_position_in_grid]]){atomic_fetch_add_explicit(a,p,memory_order_relaxed);}";
        l = [d newLibraryWithSource:src options:nil error:&e];
        OK(l, "library %s", e.localizedDescription.UTF8String ?: "");
        if (!l) return 1;
        q = [d newCommandQueue];
        const MTLPixelFormat B = MTLPixelFormatBGRA8Unorm;
        __block id<MTLRenderPipelineState> p;
        static float full[] = {-1, -1, 2, 2};
        {
            id<MTLTexture> t = tex(B, 64, 64, 1, NO, MTLStorageModeShared),
                           z = tex(MTLPixelFormatDepth32Float, 64, 64, 1, NO, MTLStorageModePrivate);
            p = mkpipe(@"vq", @"fc", B, MTLPixelFormatDepth32Float, 1, NO);
            MTLDepthStencilDescriptor *ds = [MTLDepthStencilDescriptor new];
            ds.depthCompareFunction = MTLCompareFunctionLess;
            ds.depthWriteEnabled = YES;
            id st = [d newDepthStencilStateWithDescriptor:ds];
            MTLRenderPassDescriptor *r = pass(t, 0, 0, 0);
            r.depthAttachment.texture = z;
            r.depthAttachment.loadAction = MTLLoadActionClear;
            r.depthAttachment.clearDepth = 1;
            NSError *x = run(r, ^(id<MTLRenderCommandEncoder> n) {
              [n setRenderPipelineState:p];
              [n setDepthStencilState:st];
              [n setVertexBytes:full length:16 atIndex:0];
              float a[] = {1, 0, 0, .3}, b[] = {0, 1, 0, .7};
              [n setVertexBytes:a length:16 atIndex:1];
              [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
              [n setVertexBytes:b length:16 atIndex:1];
              [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            });
            OK(!x && px(t, 9, 9, 0) == 0xffff0000, "depth test: %08x", px(t, 9, 9, 0));
        }
        {
            id<MTLTexture> t = tex(B, 64, 64, 1, NO, MTLStorageModeShared),
                           z = tex(MTLPixelFormatStencil8, 64, 64, 1, NO, MTLStorageModePrivate);
            MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
            pd.vertexFunction = [l newFunctionWithName:@"vq"];
            pd.fragmentFunction = [l newFunctionWithName:@"fc"];
            pd.colorAttachments[0].pixelFormat = B;
            pd.stencilAttachmentPixelFormat = MTLPixelFormatStencil8;
            p = [d newRenderPipelineStateWithDescriptor:pd error:&e];
            MTLDepthStencilDescriptor *w = [MTLDepthStencilDescriptor new],
                                      *u = [MTLDepthStencilDescriptor new];
            MTLStencilDescriptor *sw = [MTLStencilDescriptor new], *su = [MTLStencilDescriptor new];
            sw.depthStencilPassOperation = MTLStencilOperationReplace;
            su.stencilCompareFunction = MTLCompareFunctionEqual;
            w.frontFaceStencil = w.backFaceStencil = sw;
            u.frontFaceStencil = u.backFaceStencil = su;
            id a = [d newDepthStencilStateWithDescriptor:w], b = [d newDepthStencilStateWithDescriptor:u];
            MTLRenderPassDescriptor *r = pass(t, 0, 0, 0);
            r.stencilAttachment.texture = z;
            r.stencilAttachment.loadAction = MTLLoadActionClear;
            run(r, ^(id<MTLRenderCommandEncoder> n) {
              if (!p || !z) return;
              [n setRenderPipelineState:p];
              float left[] = {-1, -1, 1, 2}, red[] = {1, 0, 0, 0}, gr[] = {0, 1, 0, 0};
              [n setDepthStencilState:a];
              [n setStencilReferenceValue:3];
              [n setVertexBytes:left length:16 atIndex:0];
              [n setVertexBytes:red length:16 atIndex:1];
              [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
              [n setDepthStencilState:b];
              [n setVertexBytes:full length:16 atIndex:0];
              [n setVertexBytes:gr length:16 atIndex:1];
              [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            });
            OK(px(t, 9, 9, 0) == 0xff00ff00 && px(t, 50, 9, 0) == 0xff000000, "stencil: %08x %08x",
               px(t, 9, 9, 0), px(t, 50, 9, 0));
        }
        {
            id<MTLTexture> t = tex(B, 64, 64, 1, NO, MTLStorageModeShared);
            p = mkpipe(@"vq", @"fh", B, 0, 1, YES);
            run(pass(t, 0, 0, 1), ^(id<MTLRenderCommandEncoder> n) {
              [n setRenderPipelineState:p];
              [n setVertexBytes:full length:16 atIndex:0];
              float a[] = {1, 0, 0, 0};
              [n setVertexBytes:a length:16 atIndex:1];
              [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            });
            uint32_t g = px(t, 5, 5, 0);
            OK(abs((int)(g >> 16 & 255) - 128) < 2 && abs((int)(g & 255) - 128) < 2, "blending: %08x", g);
        }
        {
            id<MTLTexture> ms = tex(B, 64, 64, 4, NO, MTLStorageModePrivate),
                           t = tex(B, 64, 64, 1, NO, MTLStorageModeShared);
            p = mkpipe(@"vq", @"fc", B, 0, 4, NO);
            MTLRenderPassDescriptor *r = pass(ms, 0, 0, 0);
            r.colorAttachments[0].resolveTexture = t;
            r.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
            static float half[] = {-1, -1, 1.015625f, 2};
            run(r, ^(id<MTLRenderCommandEncoder> n) {
              [n setRenderPipelineState:p];
              [n setVertexBytes:half length:16 atIndex:0];
              float a[] = {1, 1, 1, 0};
              [n setVertexBytes:a length:16 atIndex:1];
              [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            });
            uint32_t a = px(t, 10, 9, 0), b = px(t, 32, 9, 0), o = px(t, 50, 9, 0);
            OK(a == 0xffffffff && o == 0xff000000 && (b & 255) > 90 && (b & 255) < 165,
               "4x multisampling: %08x %08x %08x", a, b, o);
        }
        {
            id<MTLTexture> t = tex(B, 64, 64, 1, YES, MTLStorageModeShared),
                           o = tex(B, 8, 8, 1, NO, MTLStorageModeShared);
            uint32_t w[64 * 64];
            for (int i = 0; i < 4096; i++)
                w[i] = (i ^ i >> 6) & 1 ? 0xffffffff : 0xff000000;
            [t replaceRegion:MTLRegionMake2D(0, 0, 64, 64) mipmapLevel:0 withBytes:w bytesPerRow:256];
            id<MTLCommandBuffer> m = [q commandBuffer];
            id<MTLBlitCommandEncoder> b = [m blitCommandEncoder];
            [b generateMipmapsForTexture:t];
            [b endEncoding];
            [m commit];
            [m waitUntilCompleted];
            p = mkpipe(@"vq", @"fl", B, 0, 1, NO);
            run(pass(o, 1, 0, 0), ^(id<MTLRenderCommandEncoder> n) {
              [n setRenderPipelineState:p];
              [n setVertexBytes:full length:16 atIndex:0];
              float w0[4] = {0};
              [n setVertexBytes:w0 length:16 atIndex:1];
              float lod = 3;
              [n setFragmentBytes:&lod length:4 atIndex:0];
              [n setFragmentTexture:t atIndex:0];
              [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            });
            uint32_t g = px(o, 4, 4, 0);
            OK(abs((int)(g & 255) - 128) < 4, "mip levels: %08x, level 6 %08x", g, px(t, 0, 0, 6));
        }
        {
            id<MTLTexture> t = tex(B, 32, 32, 1, NO, MTLStorageModeShared);
            id<MTLBuffer> a = [d newBufferWithLength:32 * 32 * 4 options:0],
                          b = [d newBufferWithLength:32 * 32 * 4 options:0];
            uint32_t *A = a.contents;
            for (int i = 0; i < 1024; i++)
                A[i] = i * 0x01010101u;
            id<MTLCommandBuffer> m = [q commandBuffer];
            id<MTLBlitCommandEncoder> x = [m blitCommandEncoder];
            [x copyFromBuffer:a
                       sourceOffset:0
                  sourceBytesPerRow:128
                sourceBytesPerImage:4096
                         sourceSize:MTLSizeMake(32, 32, 1)
                          toTexture:t
                   destinationSlice:0
                   destinationLevel:0
                  destinationOrigin:MTLOriginMake(0, 0, 0)];
            [x copyFromTexture:t
                             sourceSlice:0
                             sourceLevel:0
                            sourceOrigin:MTLOriginMake(0, 0, 0)
                              sourceSize:MTLSizeMake(32, 32, 1)
                                toBuffer:b
                       destinationOffset:0
                  destinationBytesPerRow:128
                destinationBytesPerImage:4096];
            [x endEncoding];
            [m commit];
            [m waitUntilCompleted];
            OK(!memcmp(a.contents, b.contents, 4096), "copies buffer to texture to buffer");
        }
        {
            NSDictionary *k = @{
                (id)kIOSurfaceWidth : @128,
                (id)kIOSurfaceHeight : @96,
                (id)kIOSurfaceBytesPerElement : @4,
                (id)kIOSurfacePixelFormat : @((uint32_t)'BGRA')
            };
            IOSurfaceRef s = IOSurfaceCreate((CFDictionaryRef)k);
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:B
                                                                                          width:128
                                                                                         height:96
                                                                                      mipmapped:NO];
            td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            id<MTLTexture> t = [d newTextureWithDescriptor:td iosurface:s plane:0];
            p = mkpipe(@"vq", @"fc", B, 0, 1, NO);
            run(pass(t, 0, 0, 0), ^(id<MTLRenderCommandEncoder> n) {
              [n setRenderPipelineState:p];
              float r[] = {-1, 0, 1, 1};
              [n setVertexBytes:r length:16 atIndex:0];
              float a[] = {0, 1, 1, 0};
              [n setVertexBytes:a length:16 atIndex:1];
              [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            });
            IOSurfaceLock(s, 1, 0);
            uint8_t *y = IOSurfaceGetBaseAddress(s);
            uint32_t a = *(uint32_t *)(y + IOSurfaceGetBytesPerRow(s) * 5 + 20),
                     b = *(uint32_t *)(y + IOSurfaceGetBytesPerRow(s) * 90 + 20);
            IOSurfaceUnlock(s, 1, 0);
            OK(a == 0xff00ffff && b == 0xff000000, "drawing into an IOSurface: %08x %08x", a, b);
        }
        {
            id<MTLTexture> t = tex(B, 16, 16, 1, NO, MTLStorageModeShared),
                           s = tex(B, 1, 1, 1, NO, MTLStorageModeShared);
            uint32_t w = 0xff336699;
            [s replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&w bytesPerRow:4];
            p = mkpipe(@"vt", @"fc", B, 0, 1, NO);
            run(pass(t, 0, 0, 0), ^(id<MTLRenderCommandEncoder> n) {
              if (!p) return;
              [n setRenderPipelineState:p];
              [n setVertexTexture:s atIndex:0];
              [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            });
            OK(px(t, 7, 7, 0) == w, "texture in the vertex stage: %08x", px(t, 7, 7, 0));
        }
        {
            MTLTextureDescriptor *td =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                   width:32
                                                                  height:32
                                                               mipmapped:NO];
            td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
            id<MTLTexture> a = [d newTextureWithDescriptor:td], b = [d newTextureWithDescriptor:td];
            uint32_t w[1024], o[1024];
            for (int i = 0; i < 1024; i++)
                w[i] = 0xff000000 | i * 77;
            [a replaceRegion:MTLRegionMake2D(0, 0, 32, 32) mipmapLevel:0 withBytes:w bytesPerRow:128];
            id<MTLComputePipelineState> cp =
                [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"inv"] error:&e];
            id<MTLCommandBuffer> m = [q commandBuffer];
            id<MTLComputeCommandEncoder> x = [m computeCommandEncoder];
            if (cp) {
                [x setComputePipelineState:cp];
                [x setTexture:a atIndex:0];
                [x setTexture:b atIndex:1];
                [x dispatchThreadgroups:MTLSizeMake(4, 4, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
            }
            [x endEncoding];
            [m commit];
            [m waitUntilCompleted];
            [b getBytes:o bytesPerRow:128 fromRegion:MTLRegionMake2D(0, 0, 32, 32) mipmapLevel:0];
            int wr = 0;
            for (int i = 0; i < 1024; i++)
                wr += o[i] != (0xff000000 | (~w[i] & 0xffffff));
            OK(cp && !wr, "compute on textures: %d wrong", wr);
        }
        {
            id<MTLTexture> t = tex(B, 16, 16, 1, NO, MTLStorageModeShared),
                           s = tex(B, 1, 1, 1, NO, MTLStorageModeShared),
                           s0 = tex(B, 1, 1, 1, NO, MTLStorageModeShared);
            uint32_t w = 0xff123456, z = 0xffffffff;
            [s replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&w bytesPerRow:4];
            [s0 replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&z bytesPerRow:4];
            id<MTLFunction> f = [l newFunctionWithName:@"fa"];
            id<MTLArgumentEncoder> ae = [f newArgumentEncoderWithBufferIndex:0];
            id<MTLBuffer> ab = [d newBufferWithLength:MAX(ae.encodedLength, 64) options:0];
            [ae setArgumentBuffer:ab offset:0];
            [ae setTexture:s0 atIndex:0];
            [ae setTexture:s atIndex:1];
            MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
            sd.supportArgumentBuffers = YES;
            [ae setSamplerState:[d newSamplerStateWithDescriptor:sd] atIndex:2];
            p = mkpipe(@"vq", @"fa", B, 0, 1, NO);
            run(pass(t, 0, 0, 0), ^(id<MTLRenderCommandEncoder> n) {
              if (!p) return;
              [n setRenderPipelineState:p];
              [n setVertexBytes:full length:16 atIndex:0];
              float w0[4] = {0};
              [n setVertexBytes:w0 length:16 atIndex:1];
              [n setFragmentBuffer:ab offset:0 atIndex:0];
              [n useResource:s usage:MTLResourceUsageRead];
              [n drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            });
            OK(px(t, 7, 7, 0) == w, "argument buffer: %08x", px(t, 7, 7, 0));
        }
        {
            id<MTLTexture> t = tex(B, 64, 16, 1, NO, MTLStorageModeShared);
            MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
            pd.vertexFunction = [l newFunctionWithName:@"vi"];
            pd.fragmentFunction = [l newFunctionWithName:@"fc"];
            pd.colorAttachments[0].pixelFormat = B;
            MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
            vd.attributes[0].format = MTLVertexFormatFloat2;
            vd.attributes[1].format = MTLVertexFormatUChar4Normalized;
            vd.attributes[1].offset = 8;
            vd.layouts[0].stride = 12;
            pd.vertexDescriptor = vd;
            p = [d newRenderPipelineStateWithDescriptor:pd error:&e];
            struct {
                float x, y;
                uint32_t c;
            } V[] = {{-1, -1, 0xff0000ff}, {0, -1, 0xff0000ff}, {-1, 1, 0xff0000ff}, {0, 1, 0xff0000ff}};
            uint16_t ix[] = {0, 1, 2, 2, 1, 3};
            id<MTLBuffer> vb = [d newBufferWithBytes:V length:sizeof V options:0],
                          ib = [d newBufferWithBytes:ix length:12 options:0];
            run(pass(t, 0, 0, 0), ^(id<MTLRenderCommandEncoder> n) {
              if (!p) return;
              [n setRenderPipelineState:p];
              [n setVertexBuffer:vb offset:0 atIndex:0];
              [n drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                            indexCount:6
                             indexType:MTLIndexTypeUInt16
                           indexBuffer:ib
                     indexBufferOffset:0
                         instanceCount:2];
            });
            OK(px(t, 5, 5, 0) == 0xffff0000 && px(t, 50, 5, 0) == 0xffff0000,
               "vertex layout, indices, instances: %08x %08x", px(t, 5, 5, 0), px(t, 50, 5, 0));
        }
        {
            id<MTLBuffer> a = [d newBufferWithLength:4 options:0];
            id<MTLComputePipelineState> cp =
                [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"ato"] error:&e];
            id<MTLCommandBuffer> m = [q commandBuffer];
            id<MTLComputeCommandEncoder> x = [m computeCommandEncoder];
            if (cp) {
                [x setComputePipelineState:cp];
                [x setBuffer:a offset:0 atIndex:0];
                [x dispatchThreads:MTLSizeMake(1000, 1, 1) threadsPerThreadgroup:MTLSizeMake(50, 1, 1)];
            }
            [x endEncoding];
            __block int done = 0;
            [m addCompletedHandler:^(id<MTLCommandBuffer> b) {
              done = 1;
            }];
            [m commit];
            [m waitUntilCompleted];
            usleep(20000);
            OK(*(uint32_t *)a.contents == 499500 && done, "atomics %u, handler %d", *(uint32_t *)a.contents,
               done);
        }
        {
            size_t n = 16384 * 2;
            void *mem = 0;
            posix_memalign(&mem, 16384, n);
            memset(mem, 0, n);
            id<MTLBuffer> b = [d newBufferWithBytesNoCopy:mem length:n options:0 deallocator:nil];
            id<MTLCommandBuffer> m = [q commandBuffer];
            id<MTLBlitCommandEncoder> x = [m blitCommandEncoder];
            if (b) [x fillBuffer:b range:NSMakeRange(0, n) value:0x5a];
            [x endEncoding];
            [m commit];
            [m waitUntilCompleted];
            OK(b && ((uint8_t *)mem)[n - 1] == 0x5a, "the program's own memory as a buffer: %02x",
               ((uint8_t *)mem)[n - 1]);
        }
        {
            id<MTLTexture> t = tex(B, 1024, 1024, 1, NO, MTLStorageModePrivate);
            p = mkpipe(@"vq", @"fc", B, 0, 1, NO);
            double t0 = now();
            int n = 0;
            while (now() - t0 < 1000)
                @autoreleasepool {
                    id<MTLCommandBuffer> m = [q commandBuffer];
                    id<MTLRenderCommandEncoder> x = [m renderCommandEncoderWithDescriptor:pass(t, 0, 0, 0)];
                    [x setRenderPipelineState:p];
                    for (int i = 0; i < 200; i++) {
                        float r[] = {-1 + i % 20 * .1f, -1 + i / 20 * .2f, .1f, .2f},
                              k[] = {i / 200.f, 0, 1, 0};
                        [x setVertexBytes:r length:16 atIndex:0];
                        [x setVertexBytes:k length:16 atIndex:1];
                        [x drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                    }
                    [x endEncoding];
                    [m commit];
                    [m waitUntilCompleted];
                    n++;
                }
            printf("     %d passes of 200 draws in 1 s: %.1f us a draw\n", n, 1e6 / (n * 200.0));
        }
        printf(bad ? "%d FAILED\n" : "all good\n", bad);
    }
    return bad != 0;
}
