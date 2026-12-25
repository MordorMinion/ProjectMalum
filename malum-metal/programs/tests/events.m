/* events: command buffers that wait for the processor and for each other.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
static NSString *const src = @"#include <metal_stdlib>\nusing namespace metal;\n"
                              "kernel void add(device uint*a[[buffer(0)]],constant uint&n[[buffer(1)]],uint "
                              "i[[thread_position_in_grid]]){ a[i]=a[i]*10+n; }";
static int bad;
static id<MTLComputePipelineState> p;
static void say(BOOL ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    bad += !ok;
}
/* a digit more at the end of the number in the buffer */
static void add(id<MTLCommandBuffer> c, id<MTLBuffer> b, uint32_t n) {
    id<MTLComputeCommandEncoder> x = [c computeCommandEncoder];
    [x setComputePipelineState:p];
    [x setBuffer:b offset:0 atIndex:0];
    [x setBytes:&n length:4 atIndex:1];
    [x dispatchThreads:MTLSizeMake(16, 1, 1) threadsPerThreadgroup:MTLSizeMake(16, 1, 1)];
    [x endEncoding];
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue], other = [d newCommandQueue];
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        p = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"add"] error:&e];
        if (!p) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        id<MTLBuffer> b = [d newBufferWithLength:64 options:0];
        uint32_t *number = b.contents;
        id<MTLSharedEvent> shared = [d newSharedEvent];
        id<MTLEvent> event = [d newEvent];
        say(shared != nil && event != nil && shared.signaledValue == 0, "there are events");

        /* the processor sets it after the commit; the next command buffer of the queue comes after */
        id<MTLCommandBuffer> c = [q commandBuffer], next = [q commandBuffer];
        [c encodeWaitForEvent:shared value:1];
        add(c, b, 1);
        add(next, b, 2);
        const CFAbsoluteTime since = CFAbsoluteTimeGetCurrent();
        [c commit];
        [next commit];
        const double took = CFAbsoluteTimeGetCurrent() - since;
        usleep(60000);
        const BOOL waited = number[0] == 0 && c.status < MTLCommandBufferStatusCompleted &&
                            next.status < MTLCommandBufferStatusCompleted;
        shared.signaledValue = 1;
        [next waitUntilCompleted];
        say(waited && took < 0.03, "a command buffer that waits for the processor, and -commit does not");
        say(number[0] == 12 && c.status == MTLCommandBufferStatusCompleted, "and the one after it, in order");

        /* committed before the one it waits for, which is another queue's */
        number[0] = 0;
        c = [q commandBuffer];
        [c encodeWaitForEvent:event value:7];
        add(c, b, 4);
        [c commit];
        id<MTLCommandBuffer> first = [other commandBuffer];
        add(first, b, 3);
        [first encodeSignalEvent:event value:7];
        [first commit];
        [c waitUntilCompleted];
        say(number[0] == 34, "one that waits for a later one of another queue");

        /* the other way around nobody has to wait: a thousand of them, quickly */
        id<MTLEvent> chain = [d newEvent];
        number[0] = 0;
        CFAbsoluteTime begin = CFAbsoluteTimeGetCurrent();
        for (int i = 0; i < 1000; i++) {
            c = [(i & 1 ? q : other) commandBuffer];
            if (i) [c encodeWaitForEvent:chain value:i];
            add(c, b, i % 9);
            [c encodeSignalEvent:chain value:i + 1];
            [c commit];
        }
        [c waitUntilCompleted];
        uint32_t want = 0;
        for (int i = 0; i < 1000; i++)
            want = want * 10 + i % 9;
        const double each = CFAbsoluteTimeGetCurrent() - begin;
        say(number[0] == want && each < 2, "a thousand of two queues in turn");
        printf("     %.2f ms each\n", each);

        say(c.GPUEndTime > c.GPUStartTime && c.GPUStartTime >= c.kernelStartTime && c.kernelStartTime > 0 &&
                fabs(c.GPUEndTime - CACurrentMediaTime()) < 1,
            "command buffers know when they ran");

        /* there and back within one command buffer */
        dispatch_queue_t side = dispatch_queue_create("side", NULL);
        MTLSharedEventListener *listener = [[MTLSharedEventListener alloc] initWithDispatchQueue:side];
        id<MTLSharedEvent> talk = [d newSharedEvent];
        __block uint32_t seen = 0;
        number[0] = 0;
        [talk notifyListener:listener
                     atValue:1
                       block:^(id<MTLSharedEvent> ev, uint64_t value) {
                         seen = number[0];
                         number[0] = 5;
                         ev.signaledValue = 2;
                       }];
        c = [q commandBuffer];
        add(c, b, 9);
        [c encodeSignalEvent:talk value:1];
        [c encodeWaitForEvent:talk value:2];
        add(c, b, 6);
        [c encodeSignalEvent:talk value:3];
        [c commit];
        [c waitUntilCompleted];
        say(seen == 9 && number[0] == 56 && talk.signaledValue == 3,
            "to the processor and back in the middle of a command buffer");

        /* an event that never comes ends the command buffer, and the queue goes on */
        number[0] = 0;
        c = [q commandBuffer];
        next = [q commandBuffer];
        [c encodeWaitForEvent:[d newSharedEvent] value:1];
        add(c, b, 1);
        add(next, b, 2);
        [c commit];
        [next commit];
        begin = CFAbsoluteTimeGetCurrent();
        [next waitUntilCompleted];
        say(c.status == MTLCommandBufferStatusError && c.error != nil && number[0] == 2 &&
                next.status == MTLCommandBufferStatusCompleted,
            "an event that never comes is an error, and the queue goes on");
        printf("     after %.1f s: %s\n", CFAbsoluteTimeGetCurrent() - begin,
               c.error.localizedDescription.UTF8String ?: "-");
    }
    printf(bad ? "%d BAD\n" : "all good\n", bad);
    return bad != 0;
}
