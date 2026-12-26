/* shown: the kernel's sign that the GPU still writes to an IOSurface (MALI_SURFACE_WRITING, MALI_SURFACE_WAIT), which lets
 * the picture of an OpenGL window go to the window server before it is done. Who waits goes on at the end of the last
 * writing, after its time, or when the program that writes is gone; other surfaces do not count.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
static bool (*writing)(unsigned, bool);
static bool (*wait_for)(unsigned, unsigned);
static double ms(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
}
static int bad;
static void took(const char *what, uint32_t surface, int result, double least, double most) {
    const double start = ms();
    const int got = wait_for(surface, 60000) ? 0 : -1;
    const double time = ms() - start;
    const bool right = (got == 0) == (result == 0) && time >= least && time <= most;
    printf("%s %s: %d after %.1f ms\n", right ? "ok  " : "FAIL", what, got, time);
    bad += !right;
}
int main(int argc, char **argv) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        /* the driver has opened the kernel's service in its library */
        NSString *driver = [NSString stringWithUTF8String:getenv("MALUM_PROGRAM_DRIVER") ?: ""];
        void *library = dlopen(
            [driver.stringByDeletingLastPathComponent stringByAppendingPathComponent:@"libmalum-rwa.dylib"]
                .UTF8String,
            RTLD_NOLOAD | RTLD_LAZY);
        *(void **)&writing = library ? dlsym(library, "rwa_surface_writing") : NULL;
        *(void **)&wait_for = library ? dlsym(library, "rwa_surface_wait") : NULL;
        if (!d || ![d newBufferWithLength:4 options:0] || !writing || !wait_for)
            return puts("FAIL no driver, or one without these calls"), 1;
        if (argc == 3) { /* the other program: writes for a while, or until it is killed */
            const uint32_t surface = (uint32_t)atoi(argv[1]);
            IOSurfaceRef used = IOSurfaceLookup(surface);
            if (!used || !writing(surface, true)) return 1;
            puts("writes"), fflush(stdout);
            usleep((useconds_t)atoi(argv[2]) * 1000);
            return !writing(surface, false);
        }
        IOSurfaceRef s[2];
        for (int i = 0; i < 2; i++)
            s[i] = IOSurfaceCreate((__bridge CFDictionaryRef) @{
                (id)kIOSurfaceWidth : @(64),
                (id)kIOSurfaceHeight : @(64),
                (id)kIOSurfaceBytesPerElement : @(4),
                (id)kIOSurfaceIsGlobal : @(YES)
            });
        const uint32_t one = IOSurfaceGetID(s[0]), other = IOSurfaceGetID(s[1]);
        took("nobody writes", one, 0, 0, 5);
        if (writing(one, false) || writing(0x7ffffff0, true)) puts("FAIL an end alone, or no surface"), bad++;
        writing(one, true), writing(one, true);
        took("another surface", other, 0, 0, 5);
        took("it stays longer than the time", one, -1, 55, 75);
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_MSEC), dispatch_get_global_queue(0, 0),
                       ^{
                         writing(one, false);
                       });
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 25 * NSEC_PER_MSEC), dispatch_get_global_queue(0, 0),
                       ^{
                         writing(one, false);
                       });
        took("until the second end", one, 0, 20, 45);
        for (int killed = 0; killed < 2; killed++) {
            NSTask *t = [NSTask new];
            t.executableURL = [NSURL fileURLWithPath:NSProcessInfo.processInfo.arguments[0]];
            t.arguments = @[ @(one).stringValue, killed ? @"5000" : @"40" ];
            NSPipe *said = t.standardOutput = [NSPipe pipe];
            [t launchAndReturnError:NULL];
            while (![[[NSString alloc] initWithData:said.fileHandleForReading.availableData
                                           encoding:4] containsString:@"writes"])
                if (!t.running) return puts("FAIL the other program did not begin"), 1;
            if (killed) kill(t.processIdentifier, SIGKILL);
            took(killed ? "the other program is killed" : "the other program ends", one, 0, killed ? 0 : 10,
                 killed ? 55 : 55);
            [t waitUntilExit];
        }
        puts(bad ? "BAD" : "all good");
        return bad != 0;
    }
}
