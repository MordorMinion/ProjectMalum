/* depthonly: pipelines without a fragment function draw into the depth and stencil buffers and leave the colour alone. And what they
 * wrote into the stencil of a texture that has both can be read through a view of it.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <string.h>

enum { SIZE = 64 };

static NSString *const kSource =
    @"#include <metal_stdlib>\n"
     "using namespace metal;\n"
     "vertex float4 place(uint i [[vertex_id]], constant float4 &box "
     "[[buffer(0)]], constant float &z [[buffer(1)]]) {\n"
     "    return float4(i & 1 ? box.z : box.x, i & 2 ? box.w : box.y, z, 1);\n"
     "}\n"
     "fragment float4 paint() { return float4(0, 1, 0, 1); }\n"
     "kernel void read(texture2d<uint> s [[texture(0)]], device uint *out [[buffer(0)]],\n"
     "                 uint2 at [[thread_position_in_grid]]) { out[at.y * 64 + at.x] = s.read(at).x; }\n";

static const float kLeft[4] = {-1, -1, 0, 1}, kAll[4] = {-1, -1, 1, 1};

static void quad(id<MTLRenderCommandEncoder> e, const float box[4], float z) {
    [e setVertexBytes:box length:16 atIndex:0];
    [e setVertexBytes:&z length:4 atIndex:1];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
}

/* The left half is marked without a fragment function; painting is then allowed where the mark is (stencil) or is not (depth).
 * `attached`: the first pipeline names the colour attachment, too, and must not write to it. */
static int check(id<MTLDevice> d, id<MTLLibrary> l, bool stencil, bool attached) {
    const MTLPixelFormat format = stencil ? MTLPixelFormatStencil8 : MTLPixelFormatDepth32Float;
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    NSError *error = nil;
    p.vertexFunction = [l newFunctionWithName:@"place"];
    p.colorAttachments[0].pixelFormat = attached ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatInvalid;
    if (stencil)
        p.stencilAttachmentPixelFormat = format;
    else
        p.depthAttachmentPixelFormat = format;
    id<MTLRenderPipelineState> mark = [d newRenderPipelineStateWithDescriptor:p error:&error];
    p.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    p.fragmentFunction = [l newFunctionWithName:@"paint"];
    id<MTLRenderPipelineState> paint = [d newRenderPipelineStateWithDescriptor:p error:&error];
    if (!mark || !paint) {
        printf("FAIL no pipeline: %s\n", error.localizedDescription.UTF8String);
        return 1;
    }

    MTLDepthStencilDescriptor *ds = [MTLDepthStencilDescriptor new];
    MTLStencilDescriptor *s = [MTLStencilDescriptor new];
    ds.depthCompareFunction = MTLCompareFunctionAlways;
    ds.depthWriteEnabled = !stencil;
    if (stencil) {
        s.depthStencilPassOperation = MTLStencilOperationReplace;
        ds.frontFaceStencil = ds.backFaceStencil = s;
    }
    id<MTLDepthStencilState> marking = [d newDepthStencilStateWithDescriptor:ds];
    ds.depthWriteEnabled = NO;
    if (stencil) {
        s.depthStencilPassOperation = MTLStencilOperationKeep;
        s.stencilCompareFunction = MTLCompareFunctionEqual;
        ds.frontFaceStencil = ds.backFaceStencil = s;
    } else {
        ds.depthCompareFunction = MTLCompareFunctionLess;
    }
    id<MTLDepthStencilState> testing = [d newDepthStencilStateWithDescriptor:ds];

    MTLTextureDescriptor *t =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:SIZE
                                                          height:SIZE
                                                       mipmapped:NO];
    /* what the usage is not said of can be drawn into, too */
    t.usage = attached ? MTLTextureUsageUnknown : MTLTextureUsageRenderTarget;
    t.storageMode = MTLStorageModeShared;
    id<MTLTexture> color = [d newTextureWithDescriptor:t];
    t.pixelFormat = format;
    t.storageMode = MTLStorageModePrivate;
    id<MTLTexture> hidden = [d newTextureWithDescriptor:t];

    /* two passes without `attached`, as for a shadow, whose first has no colour attachment at all */
    id<MTLCommandBuffer> c = [[d newCommandQueue] commandBuffer];
    id<MTLRenderCommandEncoder> e = nil;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 0 || !attached) {
            MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor new];
            if (pass == 1 || attached) {
                r.colorAttachments[0].texture = color;
                r.colorAttachments[0].loadAction = MTLLoadActionClear;
                r.colorAttachments[0].clearColor = MTLClearColorMake(1, 0, 0, 1);
                r.colorAttachments[0].storeAction = MTLStoreActionStore;
            }
            MTLRenderPassAttachmentDescriptor *a = stencil ? (id)r.stencilAttachment : (id)r.depthAttachment;
            a.texture = hidden;
            a.loadAction = pass == 0 ? MTLLoadActionClear : MTLLoadActionLoad;
            a.storeAction = MTLStoreActionStore;
            e = [c renderCommandEncoderWithDescriptor:r];
        }
        [e setRenderPipelineState:pass == 0 ? mark : paint];
        [e setDepthStencilState:pass == 0 ? marking : testing];
        [e setStencilReferenceValue:3];
        quad(e, pass == 0 ? kLeft : kAll, pass == 0 ? 0.25f : 0.5f);
        if (pass == 1 || !attached) [e endEncoding];
    }
    [c commit];
    [c waitUntilCompleted];

    uint32_t px[SIZE * SIZE];
    [color getBytes:px bytesPerRow:SIZE * 4 fromRegion:MTLRegionMake2D(0, 0, SIZE, SIZE) mipmapLevel:0];
    const uint32_t green = 0xff00ff00u, red = 0xffff0000u;
    unsigned wrong = 0;
    for (unsigned i = 0; i < SIZE * SIZE; i++)
        wrong += px[i] != ((i % SIZE < SIZE / 2) == stencil ? green : red);
    if (wrong || c.status != MTLCommandBufferStatusCompleted) {
        printf("FAIL %s, %s: %u pixels wrong, first row %08x %08x\n", stencil ? "stencil" : "depth",
               attached ? "one pass" : "two passes", wrong, px[0], px[SIZE - 1]);
        return 1;
    }
    return 0;
}

static int read_stencil(id<MTLDevice> d, id<MTLLibrary> l) {
    const MTLPixelFormat both = MTLPixelFormatDepth32Float_Stencil8;
    NSError *error = nil;
    MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
    p.vertexFunction = [l newFunctionWithName:@"place"];
    p.depthAttachmentPixelFormat = p.stencilAttachmentPixelFormat = both;
    id<MTLRenderPipelineState> mark = [d newRenderPipelineStateWithDescriptor:p error:&error];
    id<MTLComputePipelineState> read = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"read"]
                                                                        error:&error];
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:both
                                                                                 width:SIZE
                                                                                height:SIZE
                                                                             mipmapped:NO];
    t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
    t.storageMode = MTLStorageModePrivate;
    id<MTLTexture> texture = [d newTextureWithDescriptor:t];
    id<MTLTexture> view = [texture newTextureViewWithPixelFormat:MTLPixelFormatX32_Stencil8];
    if (!mark || !read || !view) {
        printf("FAIL stencil view: %s\n", view ? error.localizedDescription.UTF8String : "none");
        return 1;
    }
    MTLDepthStencilDescriptor *ds = [MTLDepthStencilDescriptor new];
    MTLStencilDescriptor *s = [MTLStencilDescriptor new];
    s.depthStencilPassOperation = MTLStencilOperationReplace;
    ds.frontFaceStencil = ds.backFaceStencil = s;
    MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor new];
    r.depthAttachment.texture = r.stencilAttachment.texture = texture;
    r.depthAttachment.loadAction = r.stencilAttachment.loadAction = MTLLoadActionClear;
    r.depthAttachment.storeAction = r.stencilAttachment.storeAction = MTLStoreActionStore;
    r.stencilAttachment.clearStencil = 7;
    id<MTLBuffer> out = [d newBufferWithLength:SIZE * SIZE * 4 options:0];
    id<MTLCommandBuffer> c = [[d newCommandQueue] commandBuffer];
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:r];
    [e setRenderPipelineState:mark];
    [e setDepthStencilState:[d newDepthStencilStateWithDescriptor:ds]];
    [e setStencilReferenceValue:200];
    quad(e, kLeft, 0.25f);
    [e endEncoding];
    id<MTLComputeCommandEncoder> k = [c computeCommandEncoder];
    [k setComputePipelineState:read];
    [k setTexture:view atIndex:0];
    [k setBuffer:out offset:0 atIndex:0];
    [k dispatchThreads:MTLSizeMake(SIZE, SIZE, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [k endEncoding];
    [c commit];
    [c waitUntilCompleted];
    const uint32_t *got = out.contents;
    unsigned wrong = 0;
    for (unsigned i = 0; i < SIZE * SIZE; i++)
        wrong += got[i] != (i % SIZE < SIZE / 2 ? 200 : 7);
    if (wrong)
        printf("FAIL the stencil read back is wrong at %u pixels: %u %u\n", wrong, got[0], got[SIZE - 1]);
    return wrong != 0;
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        NSError *error = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:kSource options:nil error:&error];
        if (!l) {
            printf("FAIL no library: %s\n", error.localizedDescription.UTF8String);
            return 1;
        }
        int bad = 0;
        for (int i = 0; i < 4; i++)
            bad += check(d, l, i & 1, i & 2);
        bad += read_stencil(d, l);
        if (!bad) printf("all good\n");
        return bad != 0;
    }
}
