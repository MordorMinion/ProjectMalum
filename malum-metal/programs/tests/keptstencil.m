/* keptstencil: depth and stencil stay in memory when a pass that only tests them does not store them. Metal leaves open what is there
 * after MTLStoreActionDontCare; on Apple's GPUs it is what was there before, and Apple's OpenGL relies on it: it stores neither
 * where a pass has not written to them, and loads them in the next one. The Witcher 2 has its skin and hair in the stencil.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

enum { SIZE = 256 };
static const char *const source =
    "#include <metal_stdlib>\nusing namespace metal;\n"
    "struct V { float4 at [[position]]; };\n"
    "vertex V v(uint n [[vertex_id]], constant float4 &box [[buffer(0)]]) {\n"
    "    const float2 p = float2(n & 1, n >> 1 & 1);\n"
    "    return { float4(mix(box.xy, box.zw, p), 0.5, 1) }; }\n"
    "fragment float4 f(constant float4 &colour [[buffer(0)]]) { return colour; }\n";

static id<MTLDevice> device;
static id<MTLRenderPipelineState> pipeline;
static id<MTLTexture> colour, depth;

static id<MTLDepthStencilState> state(MTLCompareFunction compare, MTLStencilOperation pass) {
    MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
    d.depthCompareFunction = MTLCompareFunctionAlways;
    d.frontFaceStencil.stencilCompareFunction = compare;
    d.frontFaceStencil.depthStencilPassOperation = pass;
    d.backFaceStencil = d.frontFaceStencil;
    return [device newDepthStencilStateWithDescriptor:d];
}

/* A box in the colour, where the stencil passes, in a pass of its own */
static void box(id<MTLCommandBuffer> commands, id<MTLDepthStencilState> how, unsigned reference,
                const float *where, const float *paint, bool first, bool stores) {
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
    pass.colorAttachments[0].texture = colour;
    pass.colorAttachments[0].loadAction = first ? MTLLoadActionClear : MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.depthAttachment.texture = pass.stencilAttachment.texture = depth;
    pass.depthAttachment.loadAction = pass.stencilAttachment.loadAction =
        first ? MTLLoadActionClear : MTLLoadActionLoad;
    pass.depthAttachment.storeAction = pass.stencilAttachment.storeAction =
        stores ? MTLStoreActionStore : MTLStoreActionDontCare;
    id<MTLRenderCommandEncoder> e = [commands renderCommandEncoderWithDescriptor:pass];
    [e setRenderPipelineState:pipeline];
    [e setDepthStencilState:how];
    [e setStencilReferenceValue:reference];
    [e setVertexBytes:where length:16 atIndex:0];
    [e setFragmentBytes:paint length:16 atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
}

int main(void) {
    @autoreleasepool {
        static const float all[] = {-1, -1, 1, 1}, left[] = {-1, -1, 0, 1};
        static const float black[4], red[] = {1, 0, 0, 1}, green[] = {0, 1, 0, 1}, blue[] = {0, 0, 1, 1};
        NSError *error = nil;
        device = MTLCreateSystemDefaultDevice();
        id<MTLLibrary> library = [device newLibraryWithSource:@(source) options:nil error:&error];
        MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
        p.vertexFunction = [library newFunctionWithName:@"v"];
        p.fragmentFunction = [library newFunctionWithName:@"f"];
        p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        p.depthAttachmentPixelFormat = p.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
        pipeline = [device newRenderPipelineStateWithDescriptor:p error:&error];
        if (!pipeline) return printf("FAIL %s\n", error.localizedDescription.UTF8String), 1;
        MTLTextureDescriptor *t =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:SIZE
                                                              height:SIZE
                                                           mipmapped:NO];
        t.usage = MTLTextureUsageRenderTarget;
        t.storageMode = MTLStorageModeShared;
        colour = [device newTextureWithDescriptor:t];
        t.pixelFormat = MTLPixelFormatDepth32Float_Stencil8;
        t.storageMode = MTLStorageModePrivate;
        depth = [device newTextureWithDescriptor:t];
        id<MTLCommandQueue> queue = [device newCommandQueue];

        int bad = 0;
        for (int waits = 0; waits < 2; waits++) { /* all in one command buffer, and one for each pass */
            __block id<MTLCommandBuffer> commands = [queue commandBuffer];
            void (^next)(void) = ^{
              if (!waits) return;
              [commands commit];
              [commands waitUntilCompleted];
              commands = [queue commandBuffer];
            };
            box(commands, state(MTLCompareFunctionAlways, MTLStencilOperationReplace), 5, left, black, true,
                true);
            next();
            box(commands, state(MTLCompareFunctionEqual, MTLStencilOperationKeep), 5, all, red, false, false);
            next();
            box(commands, state(MTLCompareFunctionEqual, MTLStencilOperationKeep), 0, all, green, false,
                false);
            next();
            box(commands, state(MTLCompareFunctionEqual, MTLStencilOperationKeep), 5, all, blue, false,
                false);
            [commands commit];
            [commands waitUntilCompleted];
            static uint32_t pixels[SIZE * SIZE];
            [colour getBytes:pixels
                 bytesPerRow:SIZE * 4
                  fromRegion:MTLRegionMake2D(0, 0, SIZE, SIZE)
                 mipmapLevel:0];
            unsigned wrong = 0;
            for (unsigned i = 0; i < SIZE * SIZE; i++)
                wrong += pixels[i] != (i % SIZE < SIZE / 2 ? 0xffff0000u : 0xff00ff00u); /* blue, green */
            if (wrong)
                printf("FAIL %s: %u pixels, %08x and %08x\n", waits ? "one by one" : "together", wrong,
                       pixels[0], pixels[SIZE - 1]);
            bad += wrong != 0;
        }
        printf("%s\n", bad ? "WRONG" : "all good");
        return bad != 0;
    }
}
