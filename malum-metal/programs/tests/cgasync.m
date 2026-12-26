/* cgasync: what CoreGraphics draws into a layer on the GPU (drawsAsynchronously) against the CPU's picture.
 *
 * Run it in the session of the logged in user: CoreAnimation draws on the GPU only for layers of a window. An operation counts only
 * when the driver's trace shows CoreAnimation's CA::CG drawing during it; otherwise the CPU would be compared with itself.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#import <CoreText/CoreText.h>
#import <Metal/Metal.h>
enum { W = 640, H = 480 };
@interface D : NSObject <CALayerDelegate> {
  @public
    void (^draw)(CGContextRef);
}
@end
@implementation D
- (void)drawLayer:(CALayer *)l inContext:(CGContextRef)c {
    draw(c);
}
- (id)actionForLayer:(CALayer *)l forKey:(NSString *)k {
    return [NSNull null];
}
@end
static void text(CGContextRef c, NSString *s, float x, float y, float size, CGColorRef col) {
    CTFontRef f = CTFontCreateWithName(CFSTR("Menlo"), size, NULL);
    NSAttributedString *a =
        [[NSAttributedString alloc] initWithString:s
                                        attributes:@{
                                            (id)kCTFontAttributeName : (__bridge id)f,
                                            (id)kCTForegroundColorAttributeName : (__bridge id)col
                                        }];
    CTLineRef l = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)a);
    CGContextSetTextPosition(c, x, y);
    CTLineDraw(l, c);
    CFRelease(l);
    CFRelease(f);
}
static const char *trace = "/tmp/cgasync.trace";
static int gpu_ops(void) {
    fflush(stderr);
    FILE *f = fopen(trace, "r");
    char l[2048];
    int n = 0;
    while (f && fgets(l, sizeof l, f))
        n += strstr(l, "CA2CG") != NULL;
    if (f) fclose(f);
    return n;
}
static NSWindow *win;
static uint32_t *shot(id<MTLDevice> d, id<MTLCommandQueue> q, void (^draw)(CGContextRef), BOOL async) {
    CALayer *l = [CALayer layer];
    D *g = [D new];
    g->draw = draw;
    l.bounds = CGRectMake(0, 0, W, H);
    l.anchorPoint = CGPointZero;
    l.delegate = g;
    l.opaque = NO;
    l.drawsAsynchronously = async;
    [win.contentView.layer addSublayer:l];
    [l setNeedsDisplay];
    [l displayIfNeeded];
    [CATransaction flush];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:async ? .35 : .05]];
    static CGImageRef (*capture)(CGRect, uint32_t, uint32_t, uint32_t);
    if (!capture) capture = dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
    uint32_t *p = calloc(W * H, 4);
    CGColorSpaceRef s = CGColorSpaceCreateDeviceRGB();
    CGContextRef c = CGBitmapContextCreate(p, W, H, 8, W * 4, s,
                                           kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGImageRef im = capture ? capture(CGRectNull, 8, (uint32_t)win.windowNumber, 1 | 16) : NULL;
    if (im) {
        CGContextDrawImage(c, CGRectMake(0, 0, W, H), im);
        CGImageRelease(im);
    }
    CGContextRelease(c);
    CGColorSpaceRelease(s);
    l.delegate = nil;
    [l removeFromSuperlayer];
    return p;
}
int main(int n, char **v) {
    @autoreleasepool {
        setenv("MALUM_METAL_TRACE", "1", 1);
        setenv("MALUM_METAL_LOG", "1", 1);
        if (!freopen(trace, "w", stderr)) {
            printf("FAIL no trace file\n");
            return 1;
        }
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        win = [[NSWindow alloc] initWithContentRect:NSMakeRect(300, 200, W, H)
                                          styleMask:NSWindowStyleMaskBorderless
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
        win.releasedWhenClosed = NO;
        win.opaque = NO;
        win.backgroundColor = NSColor.clearColor;
        win.hasShadow = NO;
        win.level = NSFloatingWindowLevel;
        win.contentView.wantsLayer = YES;
        [win orderFrontRegardless];
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.3]];
        int unproven = 0;
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        if (!d) {
            printf("FAIL no device\n");
            return 1;
        }
        id<MTLCommandQueue> q = [d newCommandQueue];
        CGColorSpaceRef s = CGColorSpaceCreateDeviceRGB();
        CGColorRef (^rgb)(float, float, float, float) = ^(float r, float g, float b, float a) {
          CGFloat k[] = {r, g, b, a};
          return CGColorCreate(s, k);
        };
        void (^base)(CGContextRef) = ^(CGContextRef c) {
          CGContextSetFillColorWithColor(c, rgb(.15, .17, .25, .85));
          CGContextFillRect(c, CGRectMake(0, 0, W, H));
        };
        uint8_t px[32 * 32 * 4];
        for (int i = 0; i < 32 * 32; i++) {
            px[i * 4] = i % 32 * 8;
            px[i * 4 + 1] = i / 32 * 8;
            px[i * 4 + 2] = 90;
            px[i * 4 + 3] = 255;
        }
        CGContextRef bc =
            CGBitmapContextCreate(px, 32, 32, 8, 128, s, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
        CGImageRef im = CGBitmapContextCreateImage(bc);
        NSArray *ops = @[
            @[
                @"fill",
                ^(CGContextRef c) {
                  base(c);
                }
            ],
            @[
                @"translucent fill",
                ^(CGContextRef c) {
                  base(c);
                  CGContextSetFillColorWithColor(c, rgb(1, 1, 1, .1));
                  CGContextFillRect(c, CGRectMake(20, 40, 500, 16));
                }
            ],
            @[
                @"copy blend",
                ^(CGContextRef c) {
                  base(c);
                  CGContextSetBlendMode(c, kCGBlendModeCopy);
                  for (int i = 0; i < 9; i++) {
                      CGContextSetFillColorWithColor(c, rgb(.3, .1 * i, .5, .7));
                      CGContextFillRect(c, CGRectMake(7, i * 45 + 8, 547, 16));
                  }
                }
            ],
            @[
                @"copy blend, clipped",
                ^(CGContextRef c) {
                  base(c);
                  CGContextAddEllipseInRect(c, CGRectMake(50, 50, 300, 300));
                  CGContextClip(c);
                  CGContextSetBlendMode(c, kCGBlendModeCopy);
                  CGContextSetFillColorWithColor(c, rgb(.8, .2, .2, .6));
                  CGContextFillRect(c, CGRectMake(0, 0, W, H));
                }
            ],
            @[
                @"clear",
                ^(CGContextRef c) {
                  base(c);
                  CGContextClearRect(c, CGRectMake(30, 30, 200, 100));
                }
            ],
            @[
                @"layer",
                ^(CGContextRef c) {
                  base(c);
                  for (int i = 0; i < 5; i++) {
                      CGContextSaveGState(c);
                      CGContextSetAlpha(c, .6);
                      CGContextBeginTransparencyLayerWithRect(c, CGRectMake(7, i * 45 + 8, 547, 16), NULL);
                      CGContextSetFillColorWithColor(c, rgb(.3, .6, .5, 1));
                      CGContextFillRect(c, CGRectMake(7, i * 45 + 8, 547, 16));
                      CGContextFillEllipseInRect(c, CGRectMake(9, i * 45 + 8, 40, 12));
                      CGContextEndTransparencyLayer(c);
                      CGContextRestoreGState(c);
                  }
                }
            ],
            @[
                @"layer, copy blend",
                ^(CGContextRef c) {
                  base(c);
                  for (int i = 0; i < 5; i++) {
                      CGContextSaveGState(c);
                      CGContextSetBlendMode(c, kCGBlendModeCopy);
                      CGContextBeginTransparencyLayerWithRect(c, CGRectMake(7, i * 45 + 8, 547, 16), NULL);
                      CGContextSetFillColorWithColor(c, rgb(.3, .6, .5, .8));
                      CGContextFillRect(c, CGRectMake(7, i * 45 + 8, 547, 16));
                      CGContextEndTransparencyLayer(c);
                      CGContextRestoreGState(c);
                  }
                }
            ],
            @[
                @"text",
                ^(CGContextRef c) {
                  base(c);
                  for (int i = 0; i < 20; i++)
                      text(c, @"Last login: Thu Dec 24 07:37:26 on console", 9, 20 + i * 22, 12,
                           rgb(.9, .9, .9, 1));
                }
            ],
            @[
                @"text on lines",
                ^(CGContextRef c) {
                  base(c);
                  for (int i = 0; i < 9; i++) {
                      CGContextSetFillColorWithColor(c, rgb(.5, .5, .9, .3));
                      CGContextFillRect(c, CGRectMake(7, i * 45 + 8, 547, 16));
                      text(c, @"[Restored Dec 24, 2026 at 7:05:42 AM]", 20, i * 45 + 11, 12,
                           rgb(.6, .6, .8, .7));
                  }
                }
            ],
            @[
                @"image",
                ^(CGContextRef c) {
                  base(c);
                  CGContextDrawImage(c, CGRectMake(20, 20, 320, 320), im);
                }
            ],
            @[
                @"image, copy blend",
                ^(CGContextRef c) {
                  base(c);
                  CGContextSetBlendMode(c, kCGBlendModeCopy);
                  CGContextSetAlpha(c, .5);
                  CGContextDrawImage(c, CGRectMake(20, 20, 64, 64), im);
                }
            ],
            @[
                @"shadow",
                ^(CGContextRef c) {
                  base(c);
                  CGContextSetShadowWithColor(c, CGSizeMake(4, -6), 9, rgb(0, 0, 0, .9));
                  CGContextSetFillColorWithColor(c, rgb(.9, .8, .2, 1));
                  CGContextFillEllipseInRect(c, CGRectMake(100, 100, 200, 150));
                }
            ],
            @[
                @"stroke",
                ^(CGContextRef c) {
                  base(c);
                  CGContextSetStrokeColorWithColor(c, rgb(.2, .9, .4, .8));
                  CGContextSetLineWidth(c, 7);
                  CGContextMoveToPoint(c, 30, 40);
                  CGContextAddCurveToPoint(c, 200, 400, 400, -100, 600, 430);
                  CGContextStrokePath(c);
                }
            ],
            @[
                @"gradient",
                ^(CGContextRef c) {
                  CGFloat k[] = {1, 0, 0, 1, 0, 0, 1, .4};
                  CGGradientRef g = CGGradientCreateWithColorComponents(s, k, NULL, 2);
                  CGContextDrawLinearGradient(c, g, CGPointMake(0, 0), CGPointMake(W, H), 0);
                }
            ]
        ];
        for (int m = 1; m < 28; m++) {
            int k = m;
            ops = [ops arrayByAddingObject:@[
                [NSString stringWithFormat:@"blend mode %d", k],
                ^(CGContextRef c) {
                  base(c);
                  /* Not .2, .7, .4: with the .8, .3, .6 below, colour dodge divides each by itself then, and the
                   * last bit decides which side of 1 that is. CoreGraphics' two ways differ above 1. */
                  CGContextSetFillColorWithColor(c, rgb(.15, .6, .3, 1));
                  CGContextFillRect(c, CGRectMake(50, 50, 300, 300));
                  CGContextSetBlendMode(c, k);
                  CGContextSetFillColorWithColor(c, rgb(.8, .3, .6, .7));
                  CGContextFillRect(c, CGRectMake(200, 100, 300, 300));
                }
            ]];
        }
        int bad = 0;
        for (NSArray *o in ops) {
            @autoreleasepool {
                if (n > 1 && ![o[0] isEqual:@(v[1])]) continue;
                uint32_t *a = shot(d, q, o[1], NO);
                int before = gpu_ops();
                uint32_t *b = shot(d, q, o[1], YES);
                int used = gpu_ops() - before;
                int far = 0, mx = 0, x0 = W, y0 = H, x1 = 0, y1 = 0, solid = 0;
                uint32_t fa = 0, fb = 0;
                for (int i = 0; i < W * H; i++) {
                    int e = 0;
                    for (int k = 0; k < 32; k += 8) {
                        int x = abs((int)(a[i] >> k & 255) - (int)(b[i] >> k & 255));
                        if (x > e) e = x;
                    }
                    solid += a[i] != 0;
                    if (e > mx) mx = e;
                    if (e > 24) {
                        if (!far) {
                            fa = a[i];
                            fb = b[i];
                        }
                        far++;
                        int x = i % W, y = i / W;
                        if (x < x0) x0 = x;
                        if (x > x1) x1 = x;
                        if (y < y0) y0 = y;
                        if (y > y1) y1 = y;
                    }
                }
                int ok = far < W * H / 400 && solid;
                if (used)
                    bad += !ok;
                else
                    unproven++;
                if (getenv("DUMP") && !ok) {
                    for (int z = 0; z < 2; z++) {
                        FILE *f =
                            fopen([NSString stringWithFormat:@"/tmp/cgd/%@.%d", o[0], z].UTF8String, "wb");
                        if (f) {
                            fwrite(z ? b : a, 4, W * H, f);
                            fclose(f);
                        }
                    }
                }
                printf("%s %-22s most %3d, %6d pixels off",
                       !used ? "CPU "
                       : ok  ? "ok  "
                             : "FAIL",
                       [o[0] UTF8String], mx, far);
                if (far) printf(" in %d..%d, %d..%d; first is %08x, should be %08x", x0, x1, y0, y1, fb, fa);
                printf(solid ? "\n" : " (nothing drawn at all)\n");
                fflush(stdout);
                free(a);
                free(b);
            }
        }
        if (unproven) printf("%d operations not drawn on the GPU: they prove nothing\n", unproven);
        printf(bad || unproven ? "%d FAILED\n" : "all good\n", bad);
        return bad || unproven;
    }
}
