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
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>
#include <dlfcn.h>
#include <math.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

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

static double seconds(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
}
static _Atomic double last; /* when a window without vsync showed a picture */

bool malum_presents_unsynced(void) {
    return seconds() - atomic_load(&last) < 0.1;
}

/* The pictures that the GPU still writes to. The window server waits 50 ms for one that is shown, and then draws the window with
 * what is there. Nothing would make it look again: a program that stops after a slow picture would leave half of it on the screen. */
@interface CALayer (Malum)
- (void)setContentsChanged;
@end
@interface NSObject (Malum)
- (IOSurfaceRef)dtvPictureOfLayer; /* DtvMetalTexture's; its -iosurface is nil */
@end
extern id objc_storeWeak(id *, id), objc_loadWeakRetained(id *);
enum { PICTURES = 32 };
static const double patience = 0.04; /* less than the window server's */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct picture {
    unsigned surface; /* 0: free */
    unsigned writers; /* command buffers on their way that write to it */
    double shown;     /* 0: not yet */
    id layer;         /* weak */
} pictures[PICTURES];

static struct picture *find(unsigned surface) {
    for (unsigned i = 0; i < PICTURES; i++)
        if (pictures[i].surface == surface) return &pictures[i];
    return NULL;
}

void malum_picture_begins(unsigned surface) {
    pthread_mutex_lock(&lock);
    struct picture *p = find(surface) ?: find(0);
    if (p) {
        if (p->surface == 0) p->shown = 0;
        p->surface = surface;
        p->writers++;
    }
    pthread_mutex_unlock(&lock);
}

static void is_shown(unsigned surface, CALayer *layer) {
    pthread_mutex_lock(&lock);
    struct picture *p = surface ? find(surface) : NULL;
    if (p) {
        p->shown = seconds();
        objc_storeWeak(&p->layer, layer);
    }
    pthread_mutex_unlock(&lock);
}

void malum_picture_done(unsigned surface) {
    CALayer *layer = nil;
    pthread_mutex_lock(&lock);
    struct picture *p = surface ? find(surface) : NULL;
    if (p && --p->writers == 0) {
        if (p->shown != 0 && seconds() - p->shown > patience) layer = objc_loadWeakRetained(&p->layer);
        objc_storeWeak(&p->layer, nil);
        p->surface = 0;
    }
    pthread_mutex_unlock(&lock);
    if (!layer) return;
    /* not here: the program may hold CoreAnimation's lock and wait for this very picture */
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
      @autoreleasepool {
          [CATransaction begin];
          [CATransaction setDisableActions:YES];
          if ([layer respondsToSelector:@selector(setContentsChanged)]) [layer setContentsChanged];
          [CATransaction commit];
      }
    });
    [layer release]; /* the block has it */
}

/* An OpenGL window's picture is shown by its NSCGLSurface, the contents of the layer, which does not know that layer. The program's
 * NSOpenGLContext does, by its view. */
@interface NSObject (MalumOpenGL)
- (id)view;
- (CALayer *)layer;
@end
static NSMapTable *layers; /* NSCGLSurface to CALayer, both weak; with `lock` */
static Class gl_surface;
static _Thread_local id showing;
static void (*original_flush)(id, SEL);
static void (*original_show)(id, SEL, CGRect);

/* -[NSOpenGLContext flushBuffer], on the program's thread */
static void flush(id self, SEL selector) {
    @autoreleasepool { /* a game may have none for its pictures */
        CALayer *layer = [[self view] layer];
        id contents = layer.contents;
        if (contents && [contents isKindOfClass:gl_surface]) {
            pthread_mutex_lock(&lock);
            if ([layers objectForKey:contents] != layer) [layers setObject:layer forKey:contents];
            pthread_mutex_unlock(&lock);
        }
    }
    original_flush(self, selector);
}

/* -[NSCGLSurface flushRect:], on the thread that translates OpenGL */
static void show(id self, SEL selector, CGRect rect) {
    showing = self;
    original_show(self, selector, rect);
    showing = nil;
}

void malum_opengl_picture_begins(unsigned surface) {
    malum_picture_begins(surface);
    if (!showing) return;
    @autoreleasepool {
        pthread_mutex_lock(&lock);
        CALayer *layer = [layers objectForKey:showing];
        pthread_mutex_unlock(&lock);
        if (layer) is_shown(surface, layer);
    }
}

void malum_watch_opengl(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
      gl_surface = objc_getClass("NSCGLSurface");
      Method flushes = class_getInstanceMethod(objc_getClass("NSOpenGLContext"), sel_getUid("flushBuffer"));
      Method shows = class_getInstanceMethod(gl_surface, sel_getUid("flushRect:"));
      if (!flushes || !shows) return;
      layers = [[NSMapTable weakToWeakObjectsMapTable] retain];
      original_flush = (void (*)(id, SEL))method_getImplementation(flushes);
      original_show = (void (*)(id, SEL, CGRect))method_getImplementation(shows);
      method_setImplementation(shows, (IMP)show);
      method_setImplementation(flushes, (IMP)flush);
    });
}

static void present(id<CAMetalDrawable> drawable, SEL selector) {
    CAMetalLayer *layer = drawable.layer;
    id texture = drawable.texture;
    IOSurfaceRef surface =
        [texture respondsToSelector:@selector(dtvPictureOfLayer)] ? [texture dtvPictureOfLayer] : NULL;
    is_shown(surface ? IOSurfaceGetID(surface) : 0, layer);
    original(drawable, selector);
    /* with two there is never one to take back: the screen has one and the other is the newest */
    if (!layer || layer.displaySyncEnabled || layer.maximumDrawableCount < 3) return;
    atomic_store(&last, seconds());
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
