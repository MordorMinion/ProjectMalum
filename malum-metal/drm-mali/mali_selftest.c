/* Exercises the MalumMali service without Mesa: buffers, address spaces, queues, a compute shader, bad arguments and
 * clean-up. Run it as root on the board; it prints one line per check and returns the number of failed ones. */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "iokit_min.h"
#include "mali_uapi.h"

#define DATA_VA 0x10000000ull
#define CODE_VA 0x20000000ull
#define DESC_VA 0x30000000ull
#define STREAM_VA 0x40000000ull
#define BO_SIZE 0x4000u

static int failed;
static int check(int ok, const char *what) {
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    failed += !ok;
    return ok;
}

static kern_return_t call(io_connect_t c, unsigned selector, const void *in, size_t in_size, void *out,
                          size_t out_size) {
    return IOConnectCallStructMethod(c, selector, in, in_size, out, out ? &out_size : NULL);
}

static io_connect_t open_service(void) {
    io_connect_t c = 0;
    io_service_t s = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching(MALI_SERVICE));
    if (s) {
        if (IOServiceOpen(s, mach_task_self(), 0, &c) != KERN_SUCCESS) c = 0;
        IOObjectRelease(s);
    }
    return c;
}

static void *map_as(io_connect_t c, uint32_t type, uint32_t cache_mode) {
    mach_vm_address_t at = 0;
    mach_vm_size_t size = 0;
    const kern_return_t kr =
        IOConnectMapMemory64(c, type, mach_task_self(), &at, &size, kIOMapAnywhere | cache_mode);
    return kr == KERN_SUCCESS ? (void *)(uintptr_t)at : NULL;
}
static void *map(io_connect_t c, uint32_t type) {
    return map_as(c, type, kIOMapWriteCombineCache);
}

static uint32_t create_bo(io_connect_t c, uint64_t size) {
    struct mali_bo bo = {0, 0, size};
    return call(c, MALI_BO_CREATE, &bo, sizeof bo, &bo, sizeof bo) == KERN_SUCCESS ? bo.handle : 0;
}

static kern_return_t bind(io_connect_t c, uint32_t vm, uint32_t bo, uint64_t va, uint64_t size,
                          uint32_t flags) {
    const struct mali_vm_bind in = {vm, bo, flags, 0, 0, va, size};
    return call(c, MALI_VM_BIND, &in, sizeof in, NULL, 0);
}

static kern_return_t drop(io_connect_t c, unsigned selector, uint32_t handle) {
    const struct mali_handle in = {handle, 0};
    return call(c, selector, &in, sizeof in, NULL, 0);
}

static double seconds(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
}

struct context {
    io_connect_t c;
    uint32_t vm, group, bo[4];
    volatile uint32_t *data, *desc;
    volatile uint64_t *code, *stream, *sync;
};

static int context_make(struct context *x, io_connect_t c, uint64_t cores) {
    static const uint64_t vas[4] = {DATA_VA, CODE_VA, DESC_VA, STREAM_VA};
    void *cpu[4];
    memset(x, 0, sizeof *x);
    x->c = c;
    struct mali_vm vm = {0};
    if (call(c, MALI_VM_CREATE, &vm, sizeof vm, &vm, sizeof vm) != KERN_SUCCESS) return 0;
    x->vm = vm.handle;
    for (int i = 0; i < 4; ++i) {
        x->bo[i] = create_bo(c, BO_SIZE);
        cpu[i] = x->bo[i] ? map(c, x->bo[i]) : NULL;
        if (!cpu[i] ||
            bind(c, x->vm, x->bo[i], vas[i], BO_SIZE, i == 1 ? 0 : MALI_BIND_NOEXEC) != KERN_SUCCESS)
            return 0;
    }
    x->data = cpu[0];
    x->code = cpu[1];
    x->desc = cpu[2];
    x->stream = cpu[3];
    struct mali_group_create g = {.vm = x->vm,
                                  .queue_count = 1,
                                  .ring_size = {65536},
                                  .queue_priority = {1},
                                  .max_compute_cores = 4,
                                  .max_fragment_cores = 4,
                                  .max_tiler_cores = 1,
                                  .group_priority = 7,
                                  .compute_core_mask = cores,
                                  .fragment_core_mask = cores,
                                  .tiler_core_mask = 1};
    struct mali_handle out = {0};
    if (call(c, MALI_GROUP_CREATE, &g, sizeof g, &out, sizeof out) != KERN_SUCCESS) return 0;
    x->group = out.handle;
    x->sync = map(c, MALI_MAP_SYNC | x->group);
    return x->sync != NULL;
}

/* The job's number, 0 on failure */
static uint64_t submit(struct context *x, unsigned instructions) {
    const struct mali_group_submit in = {x->group, 0, STREAM_VA, instructions * 8, 0};
    struct mali_group_job job = {0};
    __asm__ volatile("dsb sy" ::: "memory");
    const double limit = seconds() + 2;
    kern_return_t kr;
    do
        kr = call(x->c, MALI_GROUP_SUBMIT, &in, sizeof in, &job, sizeof job);
    while (kr == kIOReturnBusy && seconds() < limit);
    return kr == KERN_SUCCESS ? job.seqno : 0;
}

static int finished(struct context *x, uint64_t job) {
    const double limit = seconds() + 2;
    while (job && x->sync[0] < job)
        if (seconds() > limit) return 0;
    return job != 0;
}

/* Command stream instructions of Mesa's genxml/v10.xml */
static uint64_t op(uint64_t code, uint64_t reg, uint64_t value) {
    return code << 56 | reg << 48 | value;
}
#define USE_SLOTS op(23, 0, 3) /* endpoint work signals slot 3, everything else slot 0 */
#define WAIT_SLOT(n) op(3, 0, 1ull << (n) << 16)
#define ZERO_R44 op(2, 44, 0)
#define FLUSH_CACHES                                                                                         \
    op(36, 0, 3u | 3u << 4 | 2u << 8 | 44ull << 40) /* or the CPU does not see what the GPU wrote */
#define STORE(reg, address) op(21, reg, (uint64_t)(address) << 40 | 1u << 16)

static int store_job(struct context *x, uint32_t value, uint64_t va) {
    const uint64_t program[] = {USE_SLOTS,    op(1, 0, va), op(2, 2, value), STORE(2, 0),
                                WAIT_SLOT(0), ZERO_R44,     FLUSH_CACHES,    WAIT_SLOT(0)};
    for (unsigned i = 0; i < 8; ++i)
        x->stream[i] = program[i];
    return finished(x, submit(x, 8));
}

static int shader_job(struct context *x) {
    const uint64_t set = 0x01100000000000c0ull; /* IADD_IMM.i32 rN, 0, #value */
    x->code[0] = set | 0xc0ffee42ull << 8 | 0xc0ull << 40;
    x->code[1] = set | (DATA_VA + 0x100) << 8 | 0xc2ull << 40;
    x->code[2] = set | 0xc3ull << 40;
    x->code[3] = 0x7861400218000042ull; /* STORE.i32.slot0.end @r0, ^r2 */
    x->desc[0] = 8u | 1u << 4;          /* shader program: compute */
    x->desc[2] = (uint32_t)CODE_VA;
    x->desc[17] = 0x1f; /* no local storage */
    const uint64_t program[] = {op(34, 0, 1),
                                USE_SLOTS,
                                op(1, 16, DESC_VA),
                                op(1, 24, DESC_VA + 0x40),
                                op(1, 0, 0),
                                op(1, 8, 0),
                                op(2, 32, 0),
                                op(2, 33, 0),
                                op(2, 34, 0),
                                op(2, 35, 0),
                                op(2, 36, 0),
                                op(2, 37, 1),
                                op(2, 38, 1),
                                op(2, 39, 1),
                                op(4, 0, 1u | 2u << 14),
                                WAIT_SLOT(3),
                                ZERO_R44,
                                FLUSH_CACHES,
                                WAIT_SLOT(0)};
    const unsigned count = sizeof program / sizeof program[0];
    for (unsigned i = 0; i < count; ++i)
        x->stream[i] = program[i];
    return finished(x, submit(x, count)) && x->data[64] == 0xc0ffee42u;
}

/* An IOSurface of 1024x1024 BGRA pixels, or NULL. Looked up at run time: the Zig toolchain has neither framework. */
static void *surface_make(uint32_t *id, volatile uint32_t **pixels) {
    void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY);
    void *io = dlopen("/System/Library/Frameworks/IOSurface.framework/IOSurface", RTLD_LAZY);
    if (!cf || !io) return NULL;
    void *(*dictionary)(void *, long, const void *, const void *) = dlsym(cf, "CFDictionaryCreateMutable");
    void (*set)(void *, const void *, const void *) = dlsym(cf, "CFDictionarySetValue");
    void *(*number)(void *, long, const void *) = dlsym(cf, "CFNumberCreate");
    void *(*create)(void *) = dlsym(io, "IOSurfaceCreate");
    uint32_t (*get_id)(void *) = dlsym(io, "IOSurfaceGetID");
    void *(*address)(void *) = dlsym(io, "IOSurfaceGetBaseAddress");
    int (*lock)(void *, uint32_t, uint32_t *) = dlsym(io, "IOSurfaceLock");
    const struct {
        const char *key;
        int32_t value;
    } wanted[] = {{"kIOSurfaceWidth", 1024},
                  {"kIOSurfaceHeight", 1024},
                  {"kIOSurfaceBytesPerElement", 4},
                  {"kIOSurfacePixelFormat", 0x42475241}};
    void *d = dictionary(NULL, 0, dlsym(cf, "kCFTypeDictionaryKeyCallBacks"),
                         dlsym(cf, "kCFTypeDictionaryValueCallBacks"));
    for (unsigned i = 0; i < 4; ++i)
        set(d, *(void **)dlsym(io, wanted[i].key),
            number(NULL, 3 /* kCFNumberSInt32Type */, &wanted[i].value));
    void *surface = create(d);
    if (!surface || lock(surface, 0, NULL)) return NULL;
    *id = get_id(surface);
    *pixels = address(surface);
    return surface;
}

static kern_return_t import(io_connect_t c, uint32_t surface, uint32_t pid, struct mali_bo *bo) {
    const struct mali_bo_import in = {surface, pid};
    return call(c, MALI_BO_IMPORT, &in, sizeof in, bo, sizeof *bo);
}

static void surface_checks(io_connect_t c, struct context *x) {
    const uint64_t va = 0x90000000ull;
    uint32_t id = 0;
    volatile uint32_t *pixels = NULL;
    struct mali_bo bo = {0}, none = {0};
    if (!check(surface_make(&id, &pixels) != NULL, "make an IOSurface")) return;
    pixels[5000] = 77; /* in the CPU's cache, to be written back before the GPU writes beside it */
    if (!check(import(c, id, (uint32_t)getpid(), &bo) == KERN_SUCCESS && bo.size >= 4u << 20, "import it"))
        return;
    check(import(c, 0x7fffffff, (uint32_t)getpid(), &none) != KERN_SUCCESS, "refuse an unknown surface");
    check(import(c, id, 1, &none) != KERN_SUCCESS, "refuse a surface that is not the process's");
    check(bind(c, x->vm, bo.handle, va, 0x4000, 0) != KERN_SUCCESS, "refuse to map a part of it");
    check(bind(c, x->vm, bo.handle, va, bo.size, 0) == KERN_SUCCESS, "map it");
    check(bind(c, x->vm, bo.handle, va + (16u << 20), bo.size, 0) != KERN_SUCCESS, "refuse to map it twice");
    check(bind(c, x->vm, 0, va, 0x4000, 0) != KERN_SUCCESS, "refuse to unmap a part of it");
    int ok = 1;
    for (uint64_t at = 4u * 5001u; at < 4u << 20 && ok; at += 0x4f004) {
        ok = store_job(x, (uint32_t)at, va + at);
        __asm__ volatile("dc civac, %0\n\tdsb sy" ::"r"(&pixels[at / 4]));
        ok = ok && pixels[at / 4] == (uint32_t)at;
    }
    check(ok && pixels[5000] == 77, "the GPU writes into all of it");
    check(drop(c, MALI_BO_DESTROY, bo.handle) == KERN_SUCCESS && store_job(x, 9, va),
          "it lives on while mapped");
    check(bind(c, x->vm, 0, va, bo.size, 0) == KERN_SUCCESS, "unmap it");
    for (unsigned i = 0; i < 100 && ok; ++i)
        ok = import(c, id, (uint32_t)getpid(), &bo) == KERN_SUCCESS &&
             bind(c, x->vm, bo.handle, va, bo.size, 0) == KERN_SUCCESS &&
             bind(c, x->vm, 0, va, bo.size, 0) == KERN_SUCCESS &&
             drop(c, MALI_BO_DESTROY, bo.handle) == KERN_SUCCESS;
    check(ok, "import it 100 times");
}

static void context_drop(struct context *x) {
    int ok = drop(x->c, MALI_GROUP_DESTROY, x->group) == KERN_SUCCESS;
    for (int i = 0; i < 4; ++i)
        ok &= drop(x->c, MALI_BO_DESTROY, x->bo[i]) == KERN_SUCCESS;
    ok &= drop(x->c, MALI_VM_DESTROY, x->vm) == KERN_SUCCESS;
    if (!ok) check(0, "taking a context down");
}

int main(int argc, char **argv) {
    io_connect_t c = open_service();
    check(c != 0, "open the service");
    if (!c) return failed;
    struct mali_dev_info info = {0};
    check(call(c, MALI_DEV_QUERY, NULL, 0, &info, sizeof info) == KERN_SUCCESS && info.gpu_id >> 16 == 0xa867,
          "device query");
    printf("gpu 0x%x cores 0x%llx groups %u queues %u registers %u slots %u\n", info.gpu_id,
           info.shader_present, info.csg_slot_count, info.cs_slot_count, info.cs_reg_count,
           info.scoreboard_slot_count);

    struct context a, b;
    check(context_make(&a, c, info.shader_present), "first context");
    if (failed) return failed;
    check(store_job(&a, 0x600dcafe, DATA_VA) && a.data[0] == 0x600dcafe, "command stream");
    check(shader_job(&a), "compute shader");
    check(context_make(&b, c, info.shader_present), "second context");
    if (failed) return failed;
    check(store_job(&b, 0x12345678, DATA_VA) && b.data[0] == 0x12345678 && a.data[0] == 0x600dcafe,
          "the same address in two address spaces");

    check(bind(c, a.vm, a.bo[0], DATA_VA, 0x8000, 0) != KERN_SUCCESS, "refuse a mapping beyond the buffer");
    check(bind(c, a.vm, a.bo[0], 1ull << 47, 0x1000, 0) != KERN_SUCCESS, "refuse an address of the driver");
    check(bind(c, a.vm, a.bo[0], DATA_VA + 8, 0x1000, 0) != KERN_SUCCESS, "refuse an unaligned address");
    check(bind(c, a.vm, 4000, DATA_VA, 0x1000, 0) != KERN_SUCCESS, "refuse an unknown buffer");
    check(create_bo(c, 0) == 0 && create_bo(c, 1ull << 40) == 0, "refuse impossible sizes");
    check(drop(c, MALI_VM_DESTROY, a.vm) != KERN_SUCCESS, "refuse to drop an address space in use");
    io_connect_t other = open_service();
    check(other && !map(other, a.bo[0]) && drop(other, MALI_GROUP_DESTROY, a.group) != KERN_SUCCESS,
          "another client cannot reach these");
    if (other) IOServiceClose(other);

    /* A large buffer uses 2 MiB blocks; unmapping one page of it must leave the rest. */
    const uint64_t big = 6u << 20, big_va = 0x100000000ull;
    const uint32_t bo = create_bo(c, big);
    volatile uint32_t *words = bo ? map(c, bo) : NULL;
    int ok = words && bind(c, a.vm, bo, big_va, big, MALI_BIND_NOEXEC) == KERN_SUCCESS;
    for (uint64_t at = 0; ok && at < big; at += 0x80000)
        ok = words[at / 4] == 0 && store_job(&a, 0xabc00000u + (uint32_t)(at >> 12), big_va + at) &&
             words[at / 4] == 0xabc00000u + (uint32_t)(at >> 12);
    ok = ok && bind(c, a.vm, 0, big_va + 0x201000, 0x1000, 0) == KERN_SUCCESS &&
         store_job(&a, 7, big_va + 0x202000) && words[0x202000 / 4] == 7;
    check(ok, "a buffer in large blocks");
    check(drop(c, MALI_BO_DESTROY, bo) == KERN_SUCCESS && store_job(&a, 9, big_va),
          "a destroyed buffer stays while mapped");
    check(bind(c, a.vm, 0, big_va, big, 0) == KERN_SUCCESS, "unmap it");

    const struct mali_heap_create hc = {a.vm, 5, 2u << 20, 0};
    struct mali_heap heap = {0};
    check(call(c, MALI_HEAP_CREATE, &hc, sizeof hc, &heap, sizeof heap) == KERN_SUCCESS && heap.ctx_va &&
              heap.first_chunk_va && drop(c, MALI_HEAP_DESTROY, heap.handle) == KERN_SUCCESS,
          "tiler heap");

    const unsigned jobs = 20000;
    uint64_t last = 0;
    double began = seconds();
    a.stream[0] = USE_SLOTS;
    for (unsigned i = 0; i < jobs && (i == 0 || last); ++i)
        last = submit(&a, 1);
    if (!check(finished(&a, last), "20000 jobs"))
        printf("%llu jobs finished\n", (unsigned long long)a.sync[0]);
    printf("%.1f us per job\n", (seconds() - began) * 1e6 / jobs);
    began = seconds();
    ok = 1;
    for (unsigned i = 0; i < 1000 && ok; ++i)
        ok = store_job(&a, i, DATA_VA) && a.data[0] == i;
    check(ok, "1000 jobs, one at a time");
    printf("%.1f us per round trip\n", (seconds() - began) * 1e6 / 1000);

    /* Mesa copies with whatever instructions memcpy uses: that needs normal, not device memory. */
    static char text[1000];
    for (unsigned i = 0; i < sizeof text; ++i)
        text[i] = (char)(i * 7);
    memcpy((char *)(uintptr_t)a.data + 3, text, sizeof text);
    memset((char *)(uintptr_t)a.data + 2048, 0, 4096);
    check(memcmp((char *)(uintptr_t)a.data + 3, text, sizeof text) == 0, "unaligned copies");

    /* The CPU keeps an old copy of the line until it is told to drop it. */
    const uint64_t cached_va = 0x200000000ull;
    const uint32_t cached_bo = create_bo(c, BO_SIZE);
    volatile uint32_t *cached = cached_bo ? map_as(c, cached_bo, kIOMapCopybackCache) : NULL;
    ok = cached && bind(c, a.vm, cached_bo, cached_va, BO_SIZE, MALI_BIND_NOEXEC) == KERN_SUCCESS;
    for (unsigned i = 1; i <= 100 && ok; ++i) {
        ok = store_job(&a, i, cached_va);
        __asm__ volatile("dc civac, %0\n\tdsb sy" ::"r"(cached) : "memory");
        ok = ok && cached[0] == i;
    }
    check(ok, "a cached mapping");
    check(bind(c, a.vm, 0, cached_va, BO_SIZE, 0) == KERN_SUCCESS &&
              drop(c, MALI_BO_DESTROY, cached_bo) == KERN_SUCCESS,
          "drop it");
    surface_checks(c, &a);

    context_drop(&b);
    began = seconds();
    for (unsigned i = 0; i < 100 && !failed; ++i) {
        check(context_make(&b, c, info.shader_present) && shader_job(&b), "context in a loop");
        context_drop(&b);
    }
    printf("%.1f ms per context\n", (seconds() - began) * 10);

    /* Last, because it ruins the group: a write to an address that is not mapped. */
    if (argc > 1 && strcmp(argv[1], "fault") == 0) {
        (void)store_job(&a, 1, 0x7000000000ull);
        const struct mali_handle group = {a.group, 0};
        struct mali_group_state state = {0};
        kern_return_t kr = call(c, MALI_GROUP_STATE, &group, sizeof group, &state, sizeof state);
        check(kr == KERN_SUCCESS, "state after a fault");
        printf("fatal queues 0x%x\n", state.fatal_queues);
        context_drop(&a);
        check(context_make(&a, c, info.shader_present) && shader_job(&a), "a new context after a fault");
    }
    /* No clean-up: the driver has to do it when the process ends. */
    printf("%d failed\n", failed);
    return failed;
}
