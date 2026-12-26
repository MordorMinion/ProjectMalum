/* A window with vsync off takes as many pictures as its program draws.
 *
 * A CAMetalLayer hands its pictures to the window server in a queue, and -nextDrawable waits until one of them is free. The
 * window server looks into the queue at each refresh of the screen and gives back what it has passed over, so that a program
 * with three drawables got two of them for each refresh: 120 pictures a second at 60 Hz, however little it drew. On a Mac it is
 * the display hardware that shows such a layer and gives its pictures back at once, which this port has not.
 *
 * What has been passed over can be taken back as soon as there is a newer picture, and CoreAnimation has a function for it.
 * This does it after each -present and wakes up who waits in -nextDrawable. The window server takes a picture by an atomic
 * exchange, as this does: a picture that it shows or is about to show stays.
 *
 * SPDX-License-Identifier: MIT */
#import "present.h"
#import <QuartzCore/CAMetalLayer.h>
#include <dlfcn.h>
#include <math.h>
#include <objc/runtime.h>
#include <stdint.h>

typedef struct _CAImageQueue *ImageQueue;
typedef void (*Collectable)(ImageQueue, void *);
/* where a queue has its callback and what that is given, checked by known_layout() */
enum { CALLBACK = 104, CONTEXT = 112 };

static CFTypeID (*queue_type)(void);
static void (*take_back)(ImageQueue, unsigned flags, double from, double to);
static void (*original)(id, SEL);

/* CAImageQueueSetCollectableCallback() compares the new callback with the old one, which it loads from the queue: the words
 * of that code say where it lies. */
static bool known_layout(void) {
    const uint32_t *code = dlsym(RTLD_DEFAULT, "CAImageQueueSetCollectableCallback");
    return code && code[18] == 0xf9403668 /* ldr x8, [x19, #104] */ &&
           code[19] == 0xeb14011f /* cmp x8, x20 */ && code[21] == 0xf9403a68 /* ldr x8, [x19, #112] */ &&
           code[22] == 0xeb16011f /* cmp x8, x22 */;
}

static void present(id<CAMetalDrawable> drawable, SEL selector) {
    CAMetalLayer *layer = drawable.layer;
    original(drawable, selector);
    /* with two there is never one to take back: the screen has one and the other is the newest */
    if (!layer || layer.displaySyncEnabled || layer.maximumDrawableCount < 3) return;
    CFTypeRef contents = (CFTypeRef)layer.contents;
    if (!contents || CFGetTypeID(contents) != queue_type()) return;
    ImageQueue queue = (ImageQueue)CFRetain(contents);
    /* Pictures older than the newest go back whatever their time. The range is for the newest, and empty, so that it stays. */
    take_back(queue, 0, INFINITY, -INFINITY);
    const Collectable callback = *(Collectable *)((char *)queue + CALLBACK);
    if (callback) callback(queue, *(void **)((char *)queue + CONTEXT));
    CFRelease(queue);
}

void malum_present_at_once(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
      Method method = class_getInstanceMethod(objc_getClass("CAMetalDrawable"), @selector(present));
      queue_type = dlsym(RTLD_DEFAULT, "CAImageQueueGetTypeID");
      take_back = dlsym(RTLD_DEFAULT, "CAImageQueueConsumeUnconsumedInRange");
      if (!method || !queue_type || !take_back || !known_layout()) return;
      original = (void (*)(id, SEL))method_getImplementation(method);
      method_setImplementation(method, (IMP)present);
    });
}
