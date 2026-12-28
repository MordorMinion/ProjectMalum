/* order: command buffers go to the GPU in the order of -enqueue, whoever commits first. Games that fill them in several threads free
 * what one of them uses when a later one is done.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdatomic.h>
#include <unistd.h>

enum { WORDS = 1024, CHAIN = 120, THREADS = 8 };
static int failed;
static void say(bool good, const char *what) {
    printf("%s %s\n", good ? "ok  " : "BAD ", what);
    failed |= !good;
}
static void copy(id<MTLCommandBuffer> c, id<MTLBuffer> from, id<MTLBuffer> to) {
    id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
    [e copyFromBuffer:from sourceOffset:0 toBuffer:to destinationOffset:0 size:WORDS * 4];
    [e endEncoding];
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        id<MTLBuffer> made[CHAIN + 1], __strong *const b = made; /* a block cannot have the array itself */
        for (int i = 0; i <= CHAIN; i++)
            b[i] = [d newBufferWithLength:WORDS * 4 options:MTLResourceStorageModeShared];

        /* the second one is committed first */
        memset(b[0].contents, 0x5a, WORDS * 4);
        id<MTLCommandBuffer> one = [q commandBuffer], two = [q commandBuffer];
        __block atomic_int done = 0, first = 0;
        const MTLCommandBufferStatus before = one.status;
        [one enqueue];
        [two enqueue];
        say(before == MTLCommandBufferStatusNotEnqueued && one.status == MTLCommandBufferStatusEnqueued,
            "-enqueue shows in the status");
        [two addCompletedHandler:^(id<MTLCommandBuffer> c) {
          if (atomic_fetch_add(&done, 1) == 0) first = 2;
        }];
        copy(two, b[1], b[2]);
        [two commit];
        usleep(100000);
        say(two.status >= MTLCommandBufferStatusCommitted && two.status < MTLCommandBufferStatusCompleted &&
                done == 0,
            "what was committed early waits for the one before it");
        [one addCompletedHandler:^(id<MTLCommandBuffer> c) {
          if (atomic_fetch_add(&done, 1) == 0) first = 1;
        }];
        copy(one, b[0], b[1]);
        [one commit];
        [two waitUntilCompleted];
        say(first == 1 && done == 2, "the handlers come in the order of the queue");
        say(((uint32_t *)b[2].contents)[WORDS - 1] == 0x5a5a5a5a,
            "and the second one sees the work of the first");

        /* a commit without -enqueue has its place after those that are enqueued */
        memset(b[1].contents, 0, WORDS * 4);
        memset(b[2].contents, 0, WORDS * 4);
        one = [q commandBuffer];
        two = [q commandBuffer];
        [one enqueue];
        copy(two, b[1], b[2]);
        [two commit];
        copy(one, b[0], b[1]);
        [one commit];
        [two waitUntilCompleted];
        say(((uint32_t *)b[2].contents)[0] == 0x5a5a5a5a, "a commit comes after all that are enqueued");

        /* each copies the result of the one before; eight threads fill and commit them as they come */
        for (int round = 0; round < 10; round++) {
            for (int i = 1; i <= CHAIN; i++)
                memset(b[i].contents, 0, WORDS * 4);
            memset(b[0].contents, round + 1, WORDS * 4);
            NSMutableArray<id<MTLCommandBuffer>> *all = [NSMutableArray array];
            __block atomic_int next = 0, order = 0, wrong = 0;
            for (int i = 0; i < CHAIN / 2; i++) { /* a queue has 64 */
                id<MTLCommandBuffer> c = [q commandBuffer];
                [c enqueue];
                [c addCompletedHandler:^(id<MTLCommandBuffer> x) {
                  if (atomic_fetch_add(&order, 1) != i) wrong++;
                }];
                [all addObject:c];
            }
            dispatch_group_t g = dispatch_group_create();
            for (int t = 0; t < THREADS; t++)
                dispatch_group_async(g, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                  for (int i; (i = atomic_fetch_add(&next, 1)) < CHAIN / 2;) {
                      if (i % 7 == 0) usleep(300);
                      copy(all[i], b[i], b[i + 1]);
                      [all[i] commit];
                  }
                });
            dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
            [all.lastObject waitUntilCompleted];
            const uint32_t want = 0x01010101u * (round + 1);
            if (((uint32_t *)b[CHAIN / 2].contents)[7] != want || wrong || order != CHAIN / 2) {
                printf("     round %d: %08x, %d handlers out of order, %d called\n", round,
                       ((uint32_t *)b[CHAIN / 2].contents)[7], wrong, order);
                say(false, "a chain that eight threads fill");
                break;
            }
            if (round == 9) say(true, "a chain that eight threads fill, ten times");
        }
        puts(failed ? "NOT RIGHT" : "all good");
        return failed;
    }
}
