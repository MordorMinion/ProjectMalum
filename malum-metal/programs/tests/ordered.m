/* ordered: LDAPUR and STLUR in a Metal buffer, which the program sees past the cache. A Cortex-A76 has neither, and the kernel imitates
 * them. It must not do that through the cache: what STLUR stored has to be there for ordinary loads and for the GPU, and LDAPUR
 * has to load what an ordinary store or the GPU left.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <time.h>

enum { WORDS = 65536 };
static uint32_t load(const volatile uint32_t *p) {
    register const volatile uint32_t *x1 __asm__("x1") = p;
    register uint32_t w0 __asm__("w0");
    __asm__ volatile(".inst 0x99400020" : "=r"(w0) : "r"(x1) : "memory"); /* ldapur w0, [x1] */
    return w0;
}
static void store(volatile uint32_t *p, uint32_t v) {
    register volatile uint32_t *x1 __asm__("x1") = p;
    register uint32_t w0 __asm__("w0") = v;
    __asm__ volatile(".inst 0x99000020" ::"r"(w0), "r"(x1) : "memory"); /* stlur w0, [x1] */
}
static double ns(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        id<MTLBuffer> a = [d newBufferWithLength:WORDS * 4 options:0], b = [d newBufferWithLength:WORDS * 4
                                                                                          options:0];
        volatile uint32_t *const x = a.contents, *const y = b.contents;
        void (^copy)(void) = ^{
          id<MTLCommandBuffer> c = [q commandBuffer];
          id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
          [e copyFromBuffer:a sourceOffset:0 toBuffer:b destinationOffset:0 size:WORDS * 4];
          [e endEncoding];
          [c commit];
          [c waitUntilCompleted];
        };
        unsigned plain = 0, ordered = 0, gpu = 0, back = 0;
        for (uint32_t round = 0; round < 8; round++) {
            for (uint32_t i = 0; i < WORDS; i += 7) {
                x[i] = i * 3 + round;
                __asm__ volatile("dsb sy");
                ordered += load(x + i) != i * 3 + round;
                store(x + i, i * 5 + round);
                __asm__ volatile("dsb sy");
                plain += x[i] != i * 5 + round;
            }
            copy();
            for (uint32_t i = 0; i < WORDS; i += 7) {
                back += load(y + i) != i * 5 + round;
                gpu += y[i] != i * 5 + round;
            }
        }
        double t = ns();
        for (int i = 0; i < 100000; i++)
            (void)x[i & 127];
        printf("an ordinary load takes %.1f ns there\n", (ns() - t) / 1e5);
        t = ns();
        for (int i = 0; i < 100000; i++)
            store(x, (uint32_t)i);
        printf("STLUR takes %.0f ns\n", (ns() - t) / 1e5);
        printf("wrong: %u loads after a store, %u after the GPU; of STLUR's %u to a load, %u to the GPU\n",
               ordered, back, plain, gpu);
        const int bad = plain || ordered || gpu || back;
        printf("%s\n", bad ? "FAIL" : "all good");
        return bad;
    }
}
