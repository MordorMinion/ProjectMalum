/* SPDX-License-Identifier: MIT
 *
 * veneers: CFINV and RMIF in memory that the program can write to, as a translator of x86 code leaves them there. The kernel
 * replaces each by a branch to a few instructions of its own (malum-kext/flagm_veneers.cpp). Checks the flags for each
 * input, from eight threads that meet new instructions at the same time, and in a child after fork(); prints what one costs.
 * Then where there must be none: code that is mapped twice or shared, and a file in the place of the kernel's instructions.
 *
 *     cc -O2 -o veneers veneers.c && ./veneers */
#include <fcntl.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum { FUNCTIONS = 20000, WORDS = 8, THREADS = 8 };
typedef uint64_t (*function)(uint64_t x, uint64_t flags); /* the flags after it */
static uint32_t *code;
static atomic_int wrong, ready;

static const uint32_t forms[] = {
    0xd500401f, /* cfinv */
    0xba00040f, /* rmif x0, #0, #15 */
    0xba000409, /* rmif x0, #0, #9 */
    0xba010402, /* rmif x0, #2, #2 */
};
enum { FORMS = sizeof(forms) / sizeof(*forms) };

static uint64_t expected(unsigned form, uint64_t x, uint64_t flags) {
    static const unsigned mask[] = {0, 15, 9, 2}, shift[] = {0, 0, 0, 2};
    if (form == 0) return flags ^ (1u << 29);
    const uint64_t turned = shift[form] ? x >> shift[form] | x << (64 - shift[form]) : x;
    return ((flags >> 28 & ~(uint64_t)mask[form]) | (turned & mask[form])) << 28;
}

static void write_functions(uint32_t *to, int count) {
    for (int i = 0; i < count; i++) {
        uint32_t *at = to + i * WORDS;
        at[0] = 0xd51b4201; /* msr nzcv, x1 */
        at[1] = forms[i % FORMS];
        at[2] = 0xd53b4200; /* mrs x0, nzcv */
        at[3] = 0xd65f03c0; /* ret */
    }
    sys_icache_invalidate(to, (size_t)count * WORDS * 4);
}

static void write_code(void) {
    pthread_jit_write_protect_np(0);
    write_functions(code, FUNCTIONS);
    pthread_jit_write_protect_np(1);
}

/* how many of the functions from..to at the address give wrong flags */
static int wrong_ones(const uint32_t *at, int from, int to) {
    int count = 0;
    for (int i = from; i < to; i++)
        for (uint64_t flags = 0; flags < 16; flags += 5)
            count += ((function)(at + i * WORDS))((uint64_t)i * 77, flags << 28) !=
                     expected(i % FORMS, (uint64_t)i * 77, flags << 28);
    return count;
}
static int replaced(const uint32_t *at, int from, int to) {
    int count = 0;
    for (int i = from; i < to; i++)
        count += at[i * WORDS + 1] != forms[i % FORMS];
    return count;
}
static int failed;
static void say(int ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fflush(stdout);
    failed += !ok;
}
/* in a child, as an error may end it */
static void in_child(int (*test)(void), const char *what) {
    fflush(stdout);
    const pid_t child = fork();
    if (child == 0) {
        const int result = test();
        fflush(stdout);
        _exit(result);
    }
    int status = 1;
    waitpid(child, &status, 0);
    if (WIFSIGNALED(status)) printf("     signal %d\n", WTERMSIG(status));
    say(status == 0, what);
}

/* MAP_JIT is the only memory that macOS lets a program both write and execute. */
enum { SOME = 4000 };
static uint32_t *memory(void) {
    uint32_t *const at = mmap(0, SOME * WORDS * 4, PROT_READ | PROT_WRITE | PROT_EXEC,
                              MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0);
    if (at == MAP_FAILED) perror("mmap"), exit(9);
    pthread_jit_write_protect_np(0);
    write_functions(at, SOME);
    pthread_jit_write_protect_np(1);
    return at;
}

/* The same memory at another address, 512 MB away: a branch would lead somewhere else there. */
static int mapped_twice(void) {
    uint32_t *const first = memory();
    mach_vm_address_t second = (mach_vm_address_t)first + 0x20000000;
    vm_prot_t now, most;
    if (mach_vm_remap(mach_task_self(), &second, SOME * WORDS * 4, 0, VM_FLAGS_ANYWHERE, mach_task_self(),
                      (mach_vm_address_t)first, FALSE, &now, &most, VM_INHERIT_SHARE))
        return 8;
    const int bad = wrong_ones(first, 0, SOME) + wrong_ones((const uint32_t *)second, 0, SOME);
    return bad != 0 || replaced(first, 0, SOME) != 0;
}

/* Shared with a child that has no such memory where the branches lead. */
static int shared(void) {
    uint32_t *const at = memory();
    int go[2];
    if (minherit(at, SOME * WORDS * 4, VM_INHERIT_SHARE)) return 8;
    char byte = 0;
    if (pipe(go)) return 8;
    const pid_t child = fork();
    if (child == 0) {
        (void)!read(go[0], &byte, 1); /* the parent has run them all by now */
        _exit(wrong_ones(at, 0, SOME) != 0);
    }
    const int bad = wrong_ones(at, 0, SOME) + replaced(at, 0, SOME);
    (void)!write(go[1], &byte, 1);
    int status = 1;
    waitpid(child, &status, 0);
    return bad != 0 || status != 0;
}

/* The program takes the kernel's instructions away and maps a file there that it may only read. */
static int file_in_its_place(void) {
    enum { SIZE = 1 << 20 };
    uint32_t *const at = memory();
    if (wrong_ones(at, 0, SOME / 2) != 0) return 1;
    uint64_t pool = 0;
    for (int i = 0; i < SOME / 2; i++) { /* the highest that a branch leads to */
        const uint32_t w = at[i * WORDS + 1];
        const uint64_t to = (uint64_t)(at + i * WORDS + 1) + (uint64_t)((int64_t)((uint64_t)w << 38) >> 36);
        if (w >> 26 == 5 && to > pool) pool = to;
    }
    if (pool == 0) return printf("     no veneers\n"), 7;
    char name[] = "/tmp/veneersXXXXXX";
    char *const bytes = malloc(SIZE), *const after = malloc(SIZE);
    int file = mkstemp(name);
    memset(bytes, 'x', SIZE);
    if (write(file, bytes, SIZE) != SIZE) return 8;
    close(file);
    file = open(name, O_RDONLY);
    /* from the next page to the end of the 256 KB */
    char *const next = (char *)((pool & ~0x3fffull) + 0x4000);
    const size_t rest = 0x40000 - ((uint64_t)next & 0x3ffff);
    if (rest == 0x40000 || munmap(next, rest) ||
        mmap(next, rest, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_FIXED, file, 0) != next)
        return printf("     cannot map the file there\n"), 6;
    for (size_t i = 0; i < rest; i += 0x4000) /* or the kernel finds no memory there yet */
        (void)*(volatile char *)(next + i);
    const int bad = wrong_ones(at, 0, SOME);
    int changed = 0;
    if (pread(file, after, SIZE, 0) != SIZE) return 8;
    for (int i = 0; i < SIZE; i++)
        changed += after[i] != 'x';
    if (changed) printf("     %d bytes of a file that was opened for reading have changed\n", changed);
    unlink(name);
    return bad != 0 || changed != 0;
}

static void check(int from, int step) {
    uint64_t x = 0x9e3779b97f4a7c15u + (uint64_t)from;
    for (int n = 0; n < FUNCTIONS; n++) {
        const int i = (from + n * step) % FUNCTIONS;
        x = x * 6364136223846793005u + 1442695040888963407u;
        for (uint64_t flags = 0; flags < 16; flags++)
            if (((function)(code + i * WORDS))(x, flags << 28) != expected(i % FORMS, x, flags << 28))
                wrong++;
    }
}

static void *thread(void *number) {
    ready++;
    while (ready < THREADS) {
    }
    check((int)(long)number % 2, 1); /* all at the same instructions */
    return 0;
}

static double seconds(void) {
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    return (double)mach_absolute_time() * base.numer / base.denom * 1e-9;
}

int main(void) {
    code = mmap(0, FUNCTIONS * WORDS * 4, PROT_READ | PROT_WRITE | PROT_EXEC,
                MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0);
    if (code == MAP_FAILED) return perror("mmap"), 2;
    write_code();
    pthread_t threads[THREADS];
    const double start = seconds();
    for (long i = 0; i < THREADS; i++)
        pthread_create(threads + i, 0, thread, (void *)i);
    for (int i = 0; i < THREADS; i++)
        pthread_join(threads[i], 0);
    printf("%d instructions first met by %d threads: %.0f ms, %d wrong\n", FUNCTIONS, THREADS,
           (seconds() - start) * 1e3, wrong);
    for (int form = 0; form < FORMS; form++) {
        uint64_t sum = 0;
        const double then = seconds();
        for (int i = 0; i < 2000000; i++)
            sum += ((function)(code + form * WORDS))(sum, sum & 0xf0000000);
        printf("form %d: %.1f ns a call\n", form, (seconds() - then) / 2000000 * 1e9);
    }
    fflush(stdout);
    const pid_t child = fork();
    if (child == 0) {
        check(1, 7);
        write_code(); /* new ones, in the child's own copy */
        check(2, 3);
        _exit(wrong != 0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    check(0, 3);
    printf("child: %s\n", WIFEXITED(status) && !WEXITSTATUS(status) ? "ok" : "WRONG");
    in_child(mapped_twice, "code that is mapped twice stays as it is");
    in_child(shared, "code that is shared with another program stays as it is");
    in_child(file_in_its_place, "a file in the place of the kernel's instructions stays as it is");
    const int bad = wrong || status || failed;
    printf("%s\n", bad ? "WRONG" : "all good");
    return bad;
}
