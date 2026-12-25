/* inflight: what command buffers cost, and whether they overlap with the program's own work and with each other.
 *
 * SPDX-License-Identifier: MIT
 *
 * Checks results too: every step adds to what the one before it wrote, and handlers run in order, after the work. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <stdatomic.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal; kernel void add(device uint*o[[buffer(0)]],uint "
    @"g[[thread_position_in_grid]]){ o[g]+=1; } kernel void work(device uint*o[[buffer(0)]],constant "
    @"uint&n[[buffer(1)]],uint "
    @"g[[thread_position_in_grid]]){ uint v=o[g]; for(uint i=0;i<n;i++) v=v*1664525u+1013904223u; o[g]=v|1u; "
    @"}";
static id<MTLDevice> d;
static id<MTLComputePipelineState> add, work;
static double now(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
}
static void busy(double ms) {
    for (double end = now() + ms; now() < end;)
        ;
}
static void step(id<MTLCommandBuffer> c, id<MTLComputePipelineState> p, id<MTLBuffer> b, uint32_t n,
                 NSUInteger count) {
    id<MTLComputeCommandEncoder> e = [c computeCommandEncoder];
    [e setComputePipelineState:p];
    [e setBuffer:b offset:0 atIndex:0];
    [e setBytes:&n length:4 atIndex:1];
    [e dispatchThreads:MTLSizeMake(count, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    [e endEncoding];
}
/* frames with `cpu` ms of the program's own work each and `n` rounds on the GPU, three on their way at most */
static double frames(int count, double cpu, uint32_t n, int *bad) {
    id<MTLCommandQueue> q = [d newCommandQueue];
    dispatch_semaphore_t three = dispatch_semaphore_create(3);
    __block atomic_int done = 0, wrong = 0;
    double t = now();
    for (int i = 0; i < count; i++) {
        @autoreleasepool {
            dispatch_semaphore_wait(three, DISPATCH_TIME_FOREVER);
            busy(cpu);
            id<MTLCommandBuffer> c = [q commandBuffer];
            id<MTLBuffer> b = [d newBufferWithLength:65536 * 4 options:0];
            step(c, work, b, n, 65536);
            [c addCompletedHandler:^(id<MTLCommandBuffer> x) {
              const uint32_t *v = b.contents;
              if (atomic_fetch_add(&done, 1) != i || x.status != MTLCommandBufferStatusCompleted || !v[0] ||
                  !v[65535])
                  atomic_fetch_add(&wrong, 1);
              dispatch_semaphore_signal(three);
            }];
            [c commit];
        }
    }
    for (int i = 0; i < 3; i++)
        dispatch_semaphore_wait(three, DISPATCH_TIME_FOREVER);
    t = now() - t;
    for (int i = 0; i < 3; i++)
        dispatch_semaphore_signal(three);
    if (wrong || done != count) {
        printf("FAIL %d of %d frames out of order or not done when their handler ran\n", wrong, count);
        ++*bad;
    }
    return t / count;
}
int main(void) {
    @autoreleasepool {
        int bad = 0;
        NSError *e = nil;
        d = MTLCreateSystemDefaultDevice();
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        add = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"add"] error:&e];
        work = [d newComputePipelineStateWithFunction:[l newFunctionWithName:@"work"] error:&e];
        if (!add || !work) {
            printf("FAIL no pipeline: %s\n", e.localizedDescription.UTF8String);
            return 2;
        }
        id<MTLCommandQueue> q = [d newCommandQueue];
        id<MTLBuffer> b = [d newBufferWithLength:4096 * 4 options:0];
        const uint32_t *v = b.contents;
        double t = now();
        for (int i = 0; i < 200; i++) {
            @autoreleasepool {
                id<MTLCommandBuffer> c = [q commandBuffer];
                step(c, add, b, 0, 4096);
                [c commit];
                [c waitUntilCompleted];
                if (v[0] != i + 1 || v[4095] != i + 1) {
                    printf("FAIL after command buffer %d: %u %u\n", i, v[0], v[4095]);
                    bad++;
                    break;
                }
            }
        }
        printf("200 command buffers of one step: %.2f ms each\n", (now() - t) / 200);
        t = now();
        @autoreleasepool {
            id<MTLCommandBuffer> c = [q commandBuffer];
            for (int i = 0; i < 200; i++)
                step(c, add, b, 0, 4096);
            [c commit];
            [c waitUntilCompleted];
        }
        printf("one command buffer of 200 steps: %.2f ms a step\n", (now() - t) / 200);
        for (int i = 0; i < 4096; i++)
            if (v[i] != 400) {
                printf("FAIL steps that depend on each other: %u for 400 at %d\n", v[i], i);
                bad++;
                break;
            }
        /* rounds that keep the GPU busy for about 8 ms */
        uint32_t n = 2000;
        double one = frames(6, 0, n, &bad);
        n = (uint32_t)(n * 8 / (one > 0.5 ? one : 0.5));
        double gpu = frames(20, 0, n, &bad), both = frames(20, gpu, n, &bad);
        printf("the GPU alone: %.1f ms a frame; with %.1f ms of the program's own: %.1f ms (%.1f if nothing "
               "overlapped)\n",
               gpu, gpu, both, 2 * gpu);
        /* small command buffers beside a thread that keeps the GPU busy: how long a commit takes, and one with its wait */
        __block atomic_int stop = 0;
        __block int other = 0;
        dispatch_group_t g = dispatch_group_create();
        dispatch_group_async(g, dispatch_get_global_queue(0, 0), ^{
          while (!stop)
              frames(4, 0, n, &other);
        });
        busy(30);
        double commits = 0, worst = 0;
        for (int i = 0; i < 40; i++) {
            @autoreleasepool {
                id<MTLCommandBuffer> c = [q commandBuffer];
                step(c, add, b, 0, 4096);
                double s = now();
                [c commit];
                s = now() - s;
                commits += s;
                worst = MAX(worst, s);
                [c waitUntilCompleted];
            }
        }
        stop = 1;
        dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
        bad += other;
        printf("a commit beside a busy thread: %.2f ms, at most %.2f\n", commits / 40, worst);
        printf("%s\n", bad ? "FAIL" : "all good");
        return bad ? 1 : 0;
    }
}
