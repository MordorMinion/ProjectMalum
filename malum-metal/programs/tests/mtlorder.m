/* mtlorder: glorder's window, drawn with Metal. Every picture shows its number in the colours of three columns, drawn slowly in 40
 * bands over a red ground, and is presented when its command buffer is scheduled, which a driver may say before the GPU is done. On
 * the screen, or in a recording of it, no column may have two colours, and no picture an older number than the one before.
 * mtlorder [work per pixel] [seconds] [vsync] [apart] [pause]: apart, the drawable is presented by a command buffer of its own, as MoltenVK
 * does. With pause, every 21st picture is WORK heavy, the others are quick, and then nothing is drawn for a second: the heavy one has
 * to be on the screen then (its number is 20 more than a multiple of 21), however long the GPU took. It also checks for itself that handlers come in their order: each scheduled one before its completed one.
 *
 * SPDX-License-Identifier: MIT */
#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <stdatomic.h>
#include <time.h>
enum { SIDE = 480, BANDS = 40 };
static NSString *const source =
    @"#include <metal_stdlib>\nusing namespace metal;struct U{int number,work;float from,to;};struct "
    @"V{float4 "
     "p[[position]];};vertex V v(uint i[[vertex_id]],constant "
     "U&u[[buffer(0)]]){return{float4((i&1)*2.-1,mix(u."
     "from,u.to,float(i>>1)),0,1)};}fragment float4 f(V q[[stage_in]],constant U&u[[buffer(0)]]){float "
     "x=q.p.x;int d=u.number>>6*int(x/160);for(int i=0;i<u.work;i++)x=fract(x*1.37+.1);return "
     "float4(float3(d>>4&3,d>>2&3,d&3)/3+(x>2?1:0),1);}";
static double seconds(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
}
static atomic_int scheduled, completed, wrong;

int main(int argc, char **argv) {
    @autoreleasepool {
        const int work = argc > 1 ? atoi(argv[1]) : 400;
        const double most = argc > 2 ? atof(argv[2]) : 8;
        BOOL vsync = NO, apart = NO, pause = NO;
        for (int i = 3; i < argc; i++) {
            vsync |= !strcmp(argv[i], "vsync");
            apart |= !strcmp(argv[i], "apart");
            pause |= !strcmp(argv[i], "pause");
        }
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(200, 200, SIDE, SIDE)
                                                  styleMask:NSWindowStyleMaskBorderless
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
        w.level = NSFloatingWindowLevel;
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        CAMetalLayer *layer = [CAMetalLayer layer];
        layer.device = device;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.drawableSize = CGSizeMake(SIDE, SIDE);
        layer.displaySyncEnabled = vsync;
        layer.maximumDrawableCount = 3;
        layer.colorspace = w.screen.colorSpace.CGColorSpace; /* or the numbers would be converted */
        w.contentView.wantsLayer = YES;
        w.contentView.layer = layer;
        [w orderFrontRegardless];
        NSError *error = nil;
        id<MTLLibrary> library = [device newLibraryWithSource:source options:nil error:&error];
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [library newFunctionWithName:@"v"];
        d.fragmentFunction = [library newFunctionWithName:@"f"];
        d.colorAttachments[0].pixelFormat = layer.pixelFormat;
        id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:d error:&error];
        if (!state) return printf("FAIL %s\n", error.description.UTF8String), 1;
        id<MTLCommandQueue> queue = [device newCommandQueue];
        const double start = seconds();
        int n = 0;
        while (seconds() - start < most) {
            @autoreleasepool {
                id<CAMetalDrawable> drawable = [layer nextDrawable];
                MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
                pass.colorAttachments[0].texture = drawable.texture;
                pass.colorAttachments[0].loadAction = MTLLoadActionClear;
                pass.colorAttachments[0].clearColor = MTLClearColorMake(1, 0, 0, 1);
                id<MTLCommandBuffer> commands = [queue commandBuffer];
                id<MTLRenderCommandEncoder> e = [commands renderCommandEncoderWithDescriptor:pass];
                [e setRenderPipelineState:state];
                for (int i = 0; i < BANDS; i++) {
                    const struct {
                        int number, work;
                        float from, to;
                    } u = {n, pause && n % 21 != 20 ? 5 : work, (float)i * 2 / BANDS - 1,
                           (float)(i + 1) * 2 / BANDS - 1};
                    [e setVertexBytes:&u length:sizeof u atIndex:0];
                    [e setFragmentBytes:&u length:sizeof u atIndex:0];
                    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                }
                [e endEncoding];
                if (apart) {
                    [commands commit];
                    commands = [queue commandBuffer];
                }
                const int number = n;
                [commands addScheduledHandler:^(id<MTLCommandBuffer> b) {
                  (void)b;
                  if (atomic_fetch_add(&scheduled, 1) != number) atomic_fetch_add(&wrong, 1);
                  [drawable present];
                }];
                [commands addCompletedHandler:^(id<MTLCommandBuffer> b) {
                  if (atomic_fetch_add(&completed, 1) != number || atomic_load(&scheduled) <= number ||
                      b.status != MTLCommandBufferStatusCompleted)
                      atomic_fetch_add(&wrong, 1);
                }];
                [commands commit];
                n++;
                if (pause && n % 21 == 0) usleep(1000000);
                for (NSEvent *event; (event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                                 untilDate:nil
                                                                    inMode:NSDefaultRunLoopMode
                                                                   dequeue:YES]);)
                    [NSApp sendEvent:event];
            }
        }
        const double took = seconds() - start;
        for (int i = 0; i < 200 && atomic_load(&completed) < n; i++)
            usleep(10000);
        const bool ok = atomic_load(&completed) == n && atomic_load(&scheduled) == n && !atomic_load(&wrong);
        printf("%d pictures, %.0f a second, %d told of, %d done, %d out of order: %s\n", n, n / took,
               atomic_load(&scheduled), atomic_load(&completed), atomic_load(&wrong),
               ok ? "all good" : "FAIL");
        return !ok;
    }
}
