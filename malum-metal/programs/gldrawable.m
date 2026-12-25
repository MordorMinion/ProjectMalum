/* What OpenGL draws into for a window. AppleMetalOpenGLRenderer asks the device for such an object, tells it the number of the
 * window's surface, and draws into the IOSurfaces that it has. To show one, OpenGL.framework tells SkyLight its place, and
 * SkyLight, in the same program, asks the accelerator service of the kernel for it (malum-kext/accel_surface.cpp) and copies
 * it into a CAMetalLayer of the window.
 *
 * SPDX-License-Identifier: MIT */
#import "gldrawable.h"

enum { PICTURES = 16 };
enum { CLIENT_SURFACE = 0x20, SET_ID_MODE = 7, GET_SHAPE = 100, PUT_PICTURE = 101 }; /* accel_surface.cpp */
#define PICTURE_KEY CFSTR("MalumOpenGL")

/* As Metal's MTLIOAccelGLDrawable. Everything answers 0 when it went well. */
@interface MalumGLDrawable : NSObject {
    io_service_t _accelerator;
    io_connect_t _connect;
    uint32_t _surface, _width, _height, _shownWidth, _shownHeight;
    uint64_t _mode;
    IOSurfaceRef _pictures[PICTURES];
}
@end

@implementation MalumGLDrawable

- (instancetype)initWithAccelerator:(io_service_t)accelerator {
    if ((self = [super init])) {
        _accelerator = accelerator;
        IOObjectRetain(accelerator);
    }
    return self;
}
- (void)dealloc {
    [self clearDrawable];
    IOObjectRelease(_accelerator);
    [super dealloc];
}
- (void)dropPictures {
    for (uint64_t i = 0; i < PICTURES; i++) {
        if (!_pictures[i]) continue;
        IOConnectCallScalarMethod(_connect, PUT_PICTURE, (uint64_t[]){i, 0}, 2, NULL, NULL);
        malum_gl_picture_gone(_pictures[i]);
        CFRelease(_pictures[i]);
        _pictures[i] = NULL;
    }
}
- (int)clearDrawable {
    [self dropPictures];
    if (_connect) IOServiceClose(_connect);
    _connect = 0;
    _surface = 0;
    return kIOReturnSuccess;
}
- (int)setDrawableSurface:(unsigned)surface
                     mode:(uint64_t)mode
           colorDepthMode:(unsigned)depth
                     face:(unsigned)face
                    level:(unsigned)level
                 volatile:(unsigned)is_volatile
              fixedSource:(unsigned)fixed
             scaleOptions:(unsigned)options
              scaledWidth:(unsigned)width
             scaledHeight:(unsigned)height {
    (void)depth, (void)face, (void)level, (void)is_volatile, (void)options;
    uint64_t shape[3] = {0};
    uint32_t count = 3;
    if (surface != _surface || !_connect) {
        [self clearDrawable];
        kern_return_t result = IOServiceOpen(_accelerator, mach_task_self(), CLIENT_SURFACE, &_connect);
        if (result == kIOReturnSuccess)
            result =
                IOConnectCallScalarMethod(_connect, SET_ID_MODE, (uint64_t[]){surface, 0}, 2, NULL, NULL);
        if (result != kIOReturnSuccess) {
            [self clearDrawable];
            return result;
        }
        _surface = surface;
    }
    const kern_return_t result = IOConnectCallScalarMethod(_connect, GET_SHAPE, NULL, 0, shape, &count);
    if (result != kIOReturnSuccess) return result;
    _shownWidth = (uint32_t)shape[0], _shownHeight = (uint32_t)shape[1];
    if (!fixed || !width || !height) width = _shownWidth, height = _shownHeight;
    /* a window that has no size yet: OpenGL comes again when it has one */
    if (!width || !height) return kIOReturnNotReady;
    if (width != _width || height != _height || (mode ^ _mode) & 15) [self dropPictures];
    _width = width, _height = height, _mode = mode;
    return kIOReturnSuccess;
}
- (IOSurfaceRef)lookupIOSurfaceAtIndex:(NSUInteger)index CF_RETURNS_RETAINED {
    if (index >= PICTURES || !_connect || !_width) return NULL;
    if (!_pictures[index]) {
        /* eIOAccelSurfaceModeBits: ten bits a colour, or floats of 16; everything else that OpenGL has here is 8888 */
        const unsigned depth = _mode & 15, bytes = depth == 11 || depth == 12 ? 8 : 4;
        const uint32_t format = bytes == 8 ? 'RGhA' : depth == 15 ? 'l10r' : 'BGRA';
        const size_t row = IOSurfaceAlignProperty(kIOSurfaceBytesPerRow, (size_t)_width * bytes);
        IOSurfaceRef made = IOSurfaceCreate((CFDictionaryRef) @{
            (id)kIOSurfaceWidth : @(_width),
            (id)kIOSurfaceHeight : @(_height),
            (id)kIOSurfaceBytesPerElement : @(bytes),
            (id)kIOSurfaceBytesPerRow : @(row),
            (id)kIOSurfacePixelFormat : @(format)
        });
        if (!made) return NULL;
        IOSurfaceSetValue(made, PICTURE_KEY, kCFBooleanTrue);
        const uint64_t put[2] = {index, IOSurfaceGetID(made)};
        if (IOConnectCallScalarMethod(_connect, PUT_PICTURE, put, 2, NULL, NULL) != kIOReturnSuccess) {
            CFRelease(made);
            return NULL;
        }
        _pictures[index] = made;
    }
    return (IOSurfaceRef)CFRetain(_pictures[index]);
}
/* The rectangle and the interval are SkyLight's affair, which gets them from OpenGL.framework itself */
- (int)setSwapInterval:(int)interval limit:(int)limit {
    (void)interval, (void)limit;
    return kIOReturnSuccess;
}
- (int)setSwapRectX:(unsigned)x y:(unsigned)y w:(unsigned)w h:(unsigned)h {
    (void)x, (void)y, (void)w, (void)h;
    return kIOReturnSuccess;
}
- (unsigned)width {
    return _width;
}
- (unsigned)height {
    return _height;
}
- (unsigned)surfaceWidth {
    return _shownWidth;
}
- (unsigned)surfaceHeight {
    return _shownHeight;
}
- (uint64_t)windowMode {
    return _mode;
}
@end

id malum_gl_drawable(io_service_t accelerator) {
    return accelerator ? [[MalumGLDrawable alloc] initWithAccelerator:accelerator] : nil;
}
BOOL malum_gl_picture(IOSurfaceRef surface) {
    CFTypeRef value = IOSurfaceCopyValue(surface, PICTURE_KEY);
    if (value) CFRelease(value);
    return value != NULL;
}
