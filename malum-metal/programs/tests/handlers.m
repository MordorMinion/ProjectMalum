/* handlers: -waitUntilCompleted returns after the completed handlers, and one of them may wait, too.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdatomic.h>
static int bad;
static void say(BOOL ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    bad += !ok;
}
static id<MTLCommandBuffer> fill(id<MTLCommandQueue> q, id<MTLBuffer> b, uint8_t value) {
    id<MTLCommandBuffer> c = [q commandBuffer];
    id<MTLBlitCommandEncoder> x = [c blitCommandEncoder];
    [x fillBuffer:b range:NSMakeRange(0, b.length) value:value];
    [x endEncoding];
    return c;
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        id<MTLBuffer> b = [d newBufferWithLength:4096 options:MTLResourceStorageModeShared];
        const uint8_t *bytes = b.contents;
        __block atomic_int ran = 0;

        int early = 0, wrong = 0;
        for (int i = 1; i <= 50; i++) {
            id<MTLCommandBuffer> c = fill(q, b, (uint8_t)i);
            atomic_store(&ran, 0);
            for (int k = 0; k < 2; k++) {
                [c addCompletedHandler:^(id<MTLCommandBuffer> done) {
                  usleep(500);
                  if (done.status == MTLCommandBufferStatusCompleted) atomic_fetch_add(&ran, 1);
                }];
            }
            [c commit];
            [c waitUntilCompleted];
            early += atomic_load(&ran) != 2;
            wrong += bytes[4095] != (uint8_t)i;
        }
        say(early == 0, "the handlers have run when -waitUntilCompleted returns");
        say(wrong == 0, "and so has the GPU");

        /* A handler waits for its own command buffer, and for the next one, whose handler can only run after it */
        dispatch_semaphore_t both = dispatch_semaphore_create(0);
        id<MTLCommandBuffer> first = fill(q, b, 1), second = fill(q, b, 2);
        [first addCompletedHandler:^(id<MTLCommandBuffer> done) {
          [done waitUntilCompleted];
          [second waitUntilCompleted];
          dispatch_semaphore_signal(both);
        }];
        [second addCompletedHandler:^(id<MTLCommandBuffer> done) {
          dispatch_semaphore_signal(both);
        }];
        [first commit];
        [second commit];
        const dispatch_time_t limit = dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC);
        say(!dispatch_semaphore_wait(both, limit) && !dispatch_semaphore_wait(both, limit),
            "a handler may wait");
    }
    puts(bad ? "FAILED" : "all good");
    return bad != 0;
}
