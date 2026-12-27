/* borrow: buffers for more than the GPU's own memory, the rest of which is macOS's. Each is filled by the GPU, one part of it by
 * the CPU, and all of them are read again at the end, by both. Then macOS has its memory back.
 * borrow [MIB]: how much together, 4608 unless said.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <mach/mach.h>

enum { EACH = 64 << 20, PART = 65536, MOST = 256 };

static uint64_t free_mib(void) {
    vm_statistics64_data_t v;
    mach_msg_type_number_t n = HOST_VM_INFO64_COUNT;
    host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&v, &n);
    return (uint64_t)(v.free_count + v.inactive_count + v.speculative_count) * vm_page_size >> 20;
}
static uint8_t gpu_byte(unsigned i) {
    return (uint8_t)(i * 37 + 11);
}
static uint32_t cpu_word(unsigned i, unsigned at) {
    return (i + 1) * 0x9e3779b9u ^ at * 2654435761u;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queue = [device newCommandQueue];
        const unsigned count = MIN((argc > 1 ? (unsigned)atoi(argv[1]) : 4608) / (EACH >> 20), MOST);
        NSMutableArray<id<MTLBuffer>> *all = [NSMutableArray new];
        int failed = 0;
        const uint64_t before = free_mib();
        printf("the device recommends %llu MiB; macOS has %llu MiB free\n",
               device.recommendedMaxWorkingSetSize >> 20, before);
        const CFTimeInterval began = CFAbsoluteTimeGetCurrent();
        for (unsigned i = 0; i < count; i++)
            @autoreleasepool {
                id<MTLBuffer> b = [device newBufferWithLength:EACH options:MTLResourceStorageModeShared];
                if (!b) {
                    printf("FAIL no memory after %u MiB\n", i * (EACH >> 20));
                    failed = 1;
                    break;
                }
                uint32_t *part = (uint32_t *)((char *)b.contents + EACH / 2);
                for (unsigned at = 0; at < 64; at++) /* new memory is empty, whoever had it before */
                    if (((uint32_t *)b.contents)[at * (EACH / 256)] != 0) failed |= 2;
                for (unsigned at = 0; at < PART / 4; at++)
                    part[at] = cpu_word(i, at);
                [all addObject:b];
                id<MTLCommandBuffer> c = [queue commandBuffer];
                id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
                [e fillBuffer:b range:NSMakeRange(0, EACH / 2) value:gpu_byte(i)];
                [e fillBuffer:b range:NSMakeRange(EACH / 2 + PART, EACH / 2 - PART) value:gpu_byte(i)];
                [e endEncoding];
                [c commit];
                if (i % 8 == 7) [c waitUntilCompleted];
            }
        printf("%s new memory is empty\n", failed & 2 ? "FAIL" : "ok  ");
        printf("     %lu MiB in %.1f s; macOS has %llu MiB free\n", (unsigned long)all.count * (EACH >> 20),
               CFAbsoluteTimeGetCurrent() - began, free_mib());
        id<MTLBuffer> back = [device newBufferWithLength:PART * 3 options:MTLResourceStorageModeShared];
        unsigned by_gpu = 0, by_cpu = 0;
        for (unsigned i = 0; i < all.count; i++)
            @autoreleasepool {
                id<MTLCommandBuffer> c = [queue commandBuffer];
                id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
                const NSUInteger from[] = {0, EACH / 2, EACH - PART};
                for (unsigned k = 0; k < 3; k++)
                    [e copyFromBuffer:all[i]
                             sourceOffset:from[k]
                                 toBuffer:back
                        destinationOffset:k * PART
                                     size:PART];
                [e endEncoding];
                [c commit];
                [c waitUntilCompleted];
                const uint8_t *got = back.contents, *own = all[i].contents;
                BOOL gpu = c.status == MTLCommandBufferStatusCompleted, cpu = YES;
                for (unsigned at = 0; at < PART; at++) {
                    gpu &= got[at] == gpu_byte(i) && got[2 * PART + at] == gpu_byte(i);
                    cpu &= own[at * 509] == gpu_byte(i) && own[EACH - 1 - at * 251] == gpu_byte(i);
                }
                for (unsigned at = 0; at < PART / 4; at++) {
                    gpu &= ((const uint32_t *)(got + PART))[at] == cpu_word(i, at);
                    cpu &= ((const uint32_t *)(own + EACH / 2))[at] == cpu_word(i, at);
                }
                by_gpu += !gpu;
                by_cpu += !cpu;
            }
        printf("%s the GPU finds everything again: %u of %lu buffers wrong\n", by_gpu ? "FAIL" : "ok  ",
               by_gpu, (unsigned long)all.count);
        printf("%s and the CPU: %u wrong\n", by_cpu ? "FAIL" : "ok  ", by_cpu);
        [all removeAllObjects];
        all = nil;
        uint64_t after = 0;
        for (int i = 0; i < 50 && (after = free_mib()) + 512 < before; i++)
            usleep(100000);
        printf("%s macOS has it back: %llu MiB free\n", after + 512 < before ? "FAIL" : "ok  ", after);
        failed |= by_gpu || by_cpu || after + 512 < before;
        printf("%s\n", failed ? "FAILED" : "all good");
        return failed != 0;
    }
}
