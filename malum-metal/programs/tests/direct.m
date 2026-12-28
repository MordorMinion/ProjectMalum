// A file read from the drive straight into a buffer of the GPU and written from there, past macOS's cache of files (F_NOCACHE),
// as games load their data. The drive's driver looks after the CPU's caches, and the GPU's memory is not RAM for XNU on every
// board: a driver that asks XNU for its address there stops the computer.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <fcntl.h>
#include <unistd.h>

enum { BYTES = 8 << 20, PAGE = 16384 };

static uint32_t word(uint32_t i, uint32_t seed) {
    return (i + seed) * 2654435761u ^ i >> 7;
}

static int moved(ssize_t n, size_t want, const char *what) {
    if (n == (ssize_t)want) return 1;
    printf("%s: %zd of %zu bytes (%s)\n", what, n, want, n < 0 ? strerror(errno) : "short");
    return 0;
}

static int wrong(const uint32_t *p, uint32_t seed, size_t bytes) {
    int bad = 0;
    for (uint32_t i = 0; i < bytes / 4; ++i)
        bad += p[i] != word(i, seed);
    return bad;
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        char name[] = "/private/var/tmp/direct.XXXXXX";
        const int fd = mkstemp(name);
        if (!d || fd < 0) return puts("no device or no file"), 1;
        unlink(name);
        fcntl(fd, F_NOCACHE, 1);
        id<MTLBuffer> from = [d newBufferWithLength:BYTES options:MTLResourceStorageModeShared];
        id<MTLBuffer> to = [d newBufferWithLength:BYTES + PAGE options:MTLResourceStorageModeShared];
        uint32_t *plain = valloc(BYTES);
        int bad = 0;
        const size_t sizes[] = {4096, PAGE, 65536, 1 << 20, BYTES};
        for (uint32_t round = 0; round < 5; ++round) {
            const size_t n = sizes[round];
            uint32_t *const out = from.contents;
            char *const in = (char *)to.contents + (round & 1 ? 4096 : 0);
            for (uint32_t i = 0; i < n / 4; ++i)
                out[i] = word(i, round);
            memset(in, 0xEE, n);
            // GPU buffer -> drive -> ordinary memory, and -> the other GPU buffer
            if (!moved(pwrite(fd, out, n, 0), n, "write from the buffer") || fcntl(fd, F_FULLFSYNC) != 0)
                return 1;
            if (!moved(pread(fd, plain, n, 0), n, "read into memory")) return 1;
            if (!moved(pread(fd, in, n, 0), n, "read into the buffer")) return 1;
            const int a = wrong(plain, round, n), b = wrong((uint32_t *)in, round, n);
            // ... and what the GPU itself sees of it
            id<MTLBuffer> seen = [d newBufferWithLength:n options:MTLResourceStorageModeShared];
            id<MTLCommandBuffer> c = [[d newCommandQueue] commandBuffer];
            id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
            [e copyFromBuffer:to
                     sourceOffset:(NSUInteger)(in - (char *)to.contents)
                         toBuffer:seen
                destinationOffset:0
                             size:n];
            [e endEncoding];
            [c commit];
            [c waitUntilCompleted];
            const int g = wrong(seen.contents, round, n);
            printf("%8zu bytes: wrong words %d in memory, %d in the buffer, %d for the GPU\n", n, a, b, g);
            bad += a + b + g;
        }
        puts(bad ? "FAILED" : "good");
        return bad != 0;
    }
}
