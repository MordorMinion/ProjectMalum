/* Malum RK3588 stage 1: copy the payloads pack_rk3588.py appended to this image to their physical
 * addresses (EL2 stub, TrustCache, device tree, boot_args, kernel, optional ramdisk), then enter the
 * EL2 stub at EL2.
 *
 * Runs with the MMU and caches off, so every access is Device memory: no atomics, no unaligned accesses
 * (-mstrict-align), and copies through volatile pointers so the compiler emits no memcpy. U-Boot cleans
 * and invalidates the data cache before booti; stage 1 still invalidates each destination before writing
 * it, so no stale line can later shadow the data once the kernel turns caches on. */
#include <stdint.h>

#if defined(UART_16550)
#define UART_THR 0x00
#define UART_LSR 0x14
#elif defined(UART_PL011)
#define UART_DR 0x00
#define UART_FR 0x18
#else
#error "define UART_16550 or UART_PL011, and UART_BASE"
#endif

#define PLAN_MAGIC 0x31534B52u /* "RKS1" */
#define MAX_COPIES 8u
#define LINE_BYTES 64u

struct copy {
    uint64_t src_offset; /* from the image start */
    uint64_t dst_pa;
    uint64_t len; /* multiple of LINE_BYTES */
};

/* Filled in by pack_rk3588.py at this symbol's file offset; layout mirrored there. */
struct plan {
    uint32_t magic;
    uint32_t count;
    uint64_t image_bytes; /* whole image, payloads included */
    uint64_t protect_lo;  /* [protect_lo, protect_hi): every destination; the image must lie outside */
    uint64_t protect_hi;
    uint64_t entry_pa;
    struct copy copies[MAX_COPIES];
};

struct plan stage1_plan __attribute__((section(".data"), used));

void stage1_main(uintptr_t image_base) __attribute__((noreturn));

static inline uint32_t mmio_read32(uintptr_t addr) {
    return *(volatile uint32_t *)addr;
}
static inline void mmio_write32(uintptr_t addr, uint32_t v) {
    *(volatile uint32_t *)addr = v;
}

static void uart_putc(char c) {
#if defined(UART_16550)
    while (!(mmio_read32(UART_BASE + UART_LSR) & (1u << 5))) { /* THRE */
    }
    mmio_write32(UART_BASE + UART_THR, (uint8_t)c);
#else
    while (mmio_read32(UART_BASE + UART_FR) & (1u << 5)) { /* TXFF */
    }
    mmio_write32(UART_BASE + UART_DR, (uint8_t)c);
#endif
}

static void uart_flush(void) {
#if defined(UART_16550)
    while (!(mmio_read32(UART_BASE + UART_LSR) & (1u << 6))) { /* TEMT */
    }
#else
    while (mmio_read32(UART_BASE + UART_FR) & (1u << 3)) { /* BUSY */
    }
#endif
}

static void puts_(const char *s) {
    for (; *s; s++) {
        if (*s == '\n') uart_putc('\r');
        uart_putc(*s);
    }
}

static void put_hex(uint64_t v) {
    puts_("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        uart_putc("0123456789abcdef"[(v >> shift) & 0xf]);
}

static void __attribute__((noreturn)) fail(const char *why) {
    puts_("[RK3588-S1] FAIL ");
    puts_(why);
    puts_("\n[RK3588-S1] reset in 10 s\n");
    uart_flush();
    uint64_t freq, start, now;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(start));
    do {
        __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(now));
    } while (now - start < freq * 10u);
    /* PSCI SYSTEM_RESET, so that a bad image on a board without anyone near it does not need a power cycle. */
    register uint64_t x0 __asm__("x0") = 0x84000009u;
    __asm__ volatile("smc #0" : "+r"(x0)::"x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
                     "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    for (;;)
        __asm__ volatile("wfe");
}

static int overlaps(uint64_t a_lo, uint64_t a_hi, uint64_t b_lo, uint64_t b_hi) {
    return a_lo < b_hi && b_lo < a_hi;
}

static void invalidate_lines(uint64_t pa, uint64_t len) {
    for (uint64_t a = pa; a < pa + len; a += LINE_BYTES)
        __asm__ volatile("dc ivac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static void copy_words(uint64_t src, uint64_t dst, uint64_t len) {
    const volatile uint64_t *s = (const volatile uint64_t *)src;
    volatile uint64_t *d = (volatile uint64_t *)dst;
    for (uint64_t i = 0; i < len / 8; i++)
        d[i] = s[i];
}

void stage1_main(uintptr_t image_base) {
    const struct plan *p = &stage1_plan;
    puts_("\n[RK3588-S1] Malum stage 1 at ");
    put_hex(image_base);
    puts_("\n");
    if (p->magic != PLAN_MAGIC || p->count > MAX_COPIES || p->protect_lo >= p->protect_hi)
        fail("bad copy plan");

    const uint64_t image_end = image_base + p->image_bytes;
    if (image_end < image_base || overlaps(image_base, image_end, p->protect_lo, p->protect_hi)) {
        puts_("[RK3588-S1] image ");
        put_hex(image_base);
        puts_("..");
        put_hex(image_end);
        puts_(" overlaps ");
        put_hex(p->protect_lo);
        puts_("..");
        put_hex(p->protect_hi);
        puts_("\n");
        fail("load the image lower, for example at ${kernel_addr_r}");
    }

    for (uint32_t i = 0; i < p->count; i++) {
        const struct copy *c = &p->copies[i];
        if (c->src_offset > p->image_bytes || c->len > p->image_bytes - c->src_offset ||
            c->dst_pa < p->protect_lo || c->dst_pa > p->protect_hi || c->len > p->protect_hi - c->dst_pa ||
            ((c->src_offset | c->dst_pa | c->len) & (LINE_BYTES - 1)))
            fail("copy entry out of bounds or misaligned");
        puts_("[RK3588-S1] copy ");
        put_hex(c->len);
        puts_(" bytes -> ");
        put_hex(c->dst_pa);
        puts_("\n");
        invalidate_lines(c->dst_pa, c->len);
        copy_words(image_base + c->src_offset, c->dst_pa, c->len);
    }
    __asm__ volatile("dsb sy\n\tic iallu\n\tdsb sy\n\tisb" ::: "memory");

    puts_("[RK3588-S1] entering the EL2 stub at ");
    put_hex(p->entry_pa);
    puts_("\n");
    uart_flush();
    void (*stub)(void) = (void (*)(void))(uintptr_t)p->entry_pa;
    stub();
    fail("EL2 stub returned");
}
