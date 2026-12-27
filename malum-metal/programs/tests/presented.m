/* When was a drawable on screen? CAMetalDrawable's presentedTime comes from the display driver by way of the window server. Without
 * the driver's reports every handler is called, late and with the time 0: Metal's performance HUD shows no rate then.
 *
 *     presented [PICTURES]
 *
 * For a look at the HUD: MTL_HUD_ENABLED=1 presented 1200
 *
 * SPDX-License-Identifier: MIT */
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

enum { FIRST = 30 }; // the window server learns of a new window's pictures from its second or third on

int main(int argc, char **argv) {
    @autoreleasepool {
        const int pictures = argc > 1 ? atoi(argv[1]) : 180;
        if (pictures <= 2 * FIRST) return fprintf(stderr, "at least %d pictures\n", 2 * FIRST + 1), 2;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(300, 300, 640, 480)
                                                       styleMask:NSWindowStyleMaskTitled
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        CAMetalLayer *layer = [CAMetalLayer layer];
        layer.device = MTLCreateSystemDefaultDevice();
        layer.drawableSize = CGSizeMake(640, 480);
        window.contentView.wantsLayer = YES;
        window.contentView.layer = layer;
        [window orderFrontRegardless];
        id<MTLCommandQueue> queue = [layer.device newCommandQueue];
        if (!queue) return fprintf(stderr, "no Metal device\n"), 1;

        dispatch_queue_t order = dispatch_queue_create("presented", DISPATCH_QUEUE_SERIAL);
        double *shown = calloc(pictures, sizeof(*shown)), *handed = calloc(pictures, sizeof(*handed));
        __block int told = 0;
        for (int i = 0; i < pictures; i++) {
            @autoreleasepool {
                [NSApp nextEventMatchingMask:NSEventMaskAny
                                   untilDate:nil
                                      inMode:NSDefaultRunLoopMode
                                     dequeue:YES];
                id<CAMetalDrawable> drawable = [layer nextDrawable];
                MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
                pass.colorAttachments[0].texture = drawable.texture;
                pass.colorAttachments[0].loadAction = MTLLoadActionClear;
                pass.colorAttachments[0].clearColor =
                    MTLClearColorMake(0.1, 0.3, 0.5 + 0.5 * sin(i * 0.05), 1);
                pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLCommandBuffer> commands = [queue commandBuffer];
                [[commands renderCommandEncoderWithDescriptor:pass] endEncoding];
                handed[i] = CACurrentMediaTime();
                [drawable addPresentedHandler:^(id<MTLDrawable> which) {
                  const double time = which.presentedTime;
                  dispatch_async(order, ^{
                    shown[i] = time;
                    told++;
                  });
                }];
                [commands presentDrawable:drawable];
                [commands commit];
            }
        }
        usleep(300000);
        const double now = CACurrentMediaTime();
        __block int bad = 0;
        dispatch_sync(order, ^{
          int without = 0, early = 0, back = 0;
          for (int i = FIRST; i < pictures; i++) {
              if (shown[i] <= 0)
                  without++;
              else if (shown[i] < handed[i] || shown[i] > now)
                  early++;
              else if (shown[i] <= shown[i - 1])
                  back++;
          }
          printf("%d of %d told of; %d without a time, %d outside of the time they were there, %d not after "
                 "the one before; "
                 "%.1f a second\n",
                 told, pictures, without, early, back,
                 (pictures - 1 - FIRST) / (shown[pictures - 1] - shown[FIRST]));
          bad = told != pictures || without || early || back;
        });
        printf("%s\n", bad ? "WRONG" : "all good");
        return bad;
    }
}
