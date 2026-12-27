/* pace: how many pictures a second a window takes that is only cleared, and that the last one before a pause is what it shows:
 * one for each refresh of the screen with vsync, and as many as there are without it and with three drawables.
 *
 * SPDX-License-Identifier: MIT */
#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>

static id<MTLCommandQueue> queue;

static void picture(CAMetalLayer *layer, double red) {
    @autoreleasepool {
        id<CAMetalDrawable> drawable = [layer nextDrawable];
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
        pass.colorAttachments[0].texture = drawable.texture;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(red, 0, 1, 1);
        id<MTLCommandBuffer> commands = [queue commandBuffer];
        [[commands renderCommandEncoderWithDescriptor:pass] endEncoding];
        [commands presentDrawable:drawable];
        [commands commit];
    }
}

static double rate(CAMetalLayer *layer, bool vsync, unsigned drawables) {
    layer.displaySyncEnabled = vsync;
    layer.maximumDrawableCount = drawables;
    const double start = CACurrentMediaTime();
    unsigned count = 0;
    for (; CACurrentMediaTime() - start < 2; count++)
        picture(layer, 0);
    const double per_second = count / (CACurrentMediaTime() - start);
    printf("%s, %u drawables: %.0f a second\n", vsync ? "vsync" : "no vsync", drawables, per_second);
    return per_second;
}

/* What the window server shows of the layer, as the red of its first pixel */
static int shown(CAMetalLayer *layer) {
    IOSurfaceRef (*copy)(CFTypeRef) = dlsym(RTLD_DEFAULT, "CAImageQueueCopyDisplayedIOSurface");
    IOSurfaceRef surface = copy ? copy((__bridge CFTypeRef)layer.contents) : NULL;
    if (!surface) return -1;
    IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL);
    const int red = ((const uint8_t *)IOSurfaceGetBaseAddress(surface))[2];
    IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
    CFRelease(surface);
    return red;
}

static int check(CAMetalLayer *layer) {
    const double refresh = NSScreen.mainScreen.maximumFramesPerSecond;
    int bad = 0;
    /* The window server passes over some ten pictures of a window that is just coming up, whatever its vsync. */
    layer.displaySyncEnabled = YES;
    for (const double start = CACurrentMediaTime(); CACurrentMediaTime() - start < 0.5;)
        picture(layer, 0);
    for (unsigned drawables = 2; drawables <= 3; drawables++) {
        const double with = rate(layer, true, drawables);
        if (with > refresh * 1.1) {
            printf("FAIL vsync does not hold\n");
            bad++;
        }
    }
    rate(layer, false, 2);
    if (rate(layer, false, 3) < refresh * 5) {
        printf("FAIL the screen holds up a program without vsync\n");
        bad++;
    }
    unsigned other = 0, number = 0;
    for (unsigned pause = 0; pause < 100; pause++) {
        for (unsigned i = 0; i < 3 + pause % 9; i++)
            picture(layer, (20 + ++number % 200) / 255.0);
        usleep(70000);
        other += abs(shown(layer) - (int)(20 + number % 200)) > 1;
    }
    if (other) {
        printf("FAIL after %u of 100 pauses another picture than the last is shown\n", other);
        bad++;
    }
    return bad;
}

int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(300, 300, 640, 360)
                                                       styleMask:NSWindowStyleMaskTitled
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        CAMetalLayer *layer = [CAMetalLayer layer];
        layer.device = MTLCreateSystemDefaultDevice();
        layer.framebufferOnly = NO;
        layer.drawableSize = CGSizeMake(640, 360);
        queue = [layer.device newCommandQueue];
        window.contentView.wantsLayer = YES;
        window.contentView.layer = layer;
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
          sleep(1);
          const int bad = check(layer);
          if (!bad) printf("all good\n");
          exit(bad != 0);
        });
        [NSApp run];
    }
}
