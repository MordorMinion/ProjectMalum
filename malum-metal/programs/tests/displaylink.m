/* displaylink: does CAMetalDisplayLink hand out drawables? A window that changes its colour with each: seen all the time, covered
 * by another one when the link starts, and covered for a while. Run in the user's session.
 *
 * SPDX-License-Identifier: MIT */
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
@interface Link : NSObject <CAMetalDisplayLinkDelegate>
@property(strong) CAMetalLayer *layer;
@property(strong) id<MTLCommandQueue> queue;
@property unsigned calls, nothing, shown, bad;
@property(strong) NSWindow *window, *cover;
@end
@implementation Link
- (void)metalDisplayLink:(CAMetalDisplayLink *)link needsUpdate:(CAMetalDisplayLinkUpdate *)update {
    self.calls++;
    id<CAMetalDrawable> d = update.drawable;
    if (!d) {
        self.nothing++;
        return;
    }
    MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
    p.colorAttachments[0].texture = d.texture;
    p.colorAttachments[0].loadAction = MTLLoadActionClear;
    p.colorAttachments[0].storeAction = MTLStoreActionStore;
    p.colorAttachments[0].clearColor = MTLClearColorMake(0, self.calls % 60 / 60.0, 0.5, 1);
    id<MTLCommandBuffer> b = [self.queue commandBuffer];
    [[b renderCommandEncoderWithDescriptor:p] endEncoding];
    [b addCompletedHandler:^(id<MTLCommandBuffer> done) {
      self.shown++;
      (void)done;
    }];
    [b presentDrawable:d];
    [b commit];
}
- (void)cover:(BOOL)on {
    dispatch_sync(dispatch_get_main_queue(), ^{
      on ? [self.cover orderFrontRegardless] : [self.cover orderOut:nil];
    });
}
- (void)count:(double)seconds as:(const char *)what atLeast:(unsigned)least {
    self.calls = self.nothing = self.shown = 0;
    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
    printf("%s: %u calls, %u without a drawable, %u drawn in %g s%s\n", what, self.calls, self.nothing,
           self.shown, seconds, self.shown >= least ? "" : ": FAIL");
    self.bad += self.shown < least;
}
- (void)run {
    @autoreleasepool {
        [self cover:YES];
        usleep(500000);
        CAMetalDisplayLink *link = [[CAMetalDisplayLink alloc] initWithMetalLayer:self.layer];
        link.delegate = self;
        [link addToRunLoop:NSRunLoop.currentRunLoop forMode:NSDefaultRunLoopMode];
        [self count:2 as:"covered from the start" atLeast:0];
        [self cover:NO];
        [self count:3 as:"uncovered" atLeast:130];
        [self cover:YES];
        [self count:2 as:"covered" atLeast:0];
        [self cover:NO];
        [self count:3 as:"uncovered again" atLeast:130];
        printf("%s\n", self.bad ? "FAIL" : "all good");
        exit(self.bad != 0);
    }
}
@end
int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 200, 400, 300)
                                                  styleMask:NSWindowStyleMaskTitled
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
        CAMetalLayer *l = [CAMetalLayer layer];
        l.device = MTLCreateSystemDefaultDevice();
        l.pixelFormat = MTLPixelFormatBGRA8Unorm;
        l.drawableSize = CGSizeMake(400, 300);
        w.contentView.layer = l;
        w.contentView.wantsLayer = YES;
        [w makeKeyAndOrderFront:nil];
        Link *k = [Link new];
        k.layer = l;
        k.queue = [l.device newCommandQueue];
        k.window = w;
        k.cover = [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 150, 500, 450)
                                              styleMask:NSWindowStyleMaskBorderless
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
        k.cover.backgroundColor = NSColor.grayColor;
        k.cover.opaque = YES;
        k.cover.releasedWhenClosed = NO;
        [NSThread detachNewThreadSelector:@selector(run) toTarget:k withObject:nil];
        [NSApp run];
    }
}
