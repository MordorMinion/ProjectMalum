/* hello-el2: M1 bare-metal check of the RK3588 boot environment.
 *
 * Two ways in. From U-Boot's booti it runs with the MMU and caches off, where every access is to Device
 * memory, so the code avoids atomics and unaligned accesses (-mstrict-align) and reads the FDT a byte at a
 * time. From U-Boot's go (after bootm start/loados/prep has applied the same device tree fixups as booti)
 * it runs with U-Boot's MMU and caches on and returns to U-Boot, which saves the report buffer (below) to
 * the SD card: see sdcard.py. Secondary cores always start with the MMU off, so the boot core cleans the
 * image to memory before each CPU_ON and invalidates it afterwards. The boot
 * core prints the FDT memory map (banks, memreserve, /reserved-memory), then starts each other core
 * through PSCI CPU_ON one at a time; each core dumps its ID registers and checks the M1 exit criteria,
 * then turns itself off with PSCI CPU_OFF. */
#include <stdint.h>
#include "board.h"

#define PSCI_VERSION 0x84000000UL
#define PSCI_CPU_OFF 0x84000002UL
#define PSCI_CPU_ON 0xc4000003UL
#define PSCI_FEATURES 0x8400000aUL
#define PSCI_SYSTEM_RESET 0x84000009UL
#define MPIDR_AFF_MASK 0xff00ffffffUL
#define SECONDARY_TIMEOUT_MS 1000

extern char secondary_entry[] __attribute__((visibility("hidden")));

static const uint64_t secondary_mpidrs[] = SECONDARY_MPIDRS;
#define NUM_MPIDRS (sizeof(secondary_mpidrs) / sizeof(secondary_mpidrs[0]))
_Static_assert(NUM_MPIDRS < MAX_SLOTS, "one stack slot per started core plus the boot core");

/* Written by a secondary core, polled by the boot core: 0 running, 1 passed, 2 failed. */
static volatile uint32_t slot_state[MAX_SLOTS];

#define READ_SYSREG(reg)                                                                                     \
    ({                                                                                                       \
        uint64_t v_;                                                                                         \
        __asm__ volatile("mrs %0, " #reg : "=r"(v_));                                                        \
        v_;                                                                                                  \
    })

extern char _start[] __attribute__((visibility("hidden")));
extern char __bss_end[] __attribute__((visibility("hidden")));

/* ---- Report buffer ----
 * Everything printed is also appended here (without the carriage returns), at the start of .bss, which
 * hello.ld places at image offset REPORT_OFFSET. report_finish() writes "m1len=<hex>" into env[] so that a
 * U-Boot script can `env import -t` the length and save text[] to a file. */
#define REPORT_ENV_BYTES 0x100
#define REPORT_TEXT_BYTES 0xff00
static volatile struct {
    char env[REPORT_ENV_BYTES];
    char text[REPORT_TEXT_BYTES];
} m1_report __attribute__((section(".bss.m1report"), aligned(64), used));
static volatile uint32_t report_len, report_lost;

static void report_putc(char c) {
    if (c == '\r') return;
    if (report_len < REPORT_TEXT_BYTES - 64) /* keep room for the truncation note */
        m1_report.text[report_len++] = c;
    else
        report_lost++;
}

/* Clean and invalidate the whole image (code, data, report, stacks) to the point of coherency. Needed when
 * the boot core runs with caches on (U-Boot go) and a secondary core with them off; harmless otherwise. */
static void sync_image(void) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = 4u << ((ctr >> 16) & 0xf);
    __asm__ volatile("dsb sy" ::: "memory");
    for (uintptr_t a = (uintptr_t)_start & ~(line - 1); a < (uintptr_t)__bss_end; a += line)
        __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

/* ---- UART ---- */

static inline void mmio_write32(uintptr_t addr, uint32_t v) {
    *(volatile uint32_t *)addr = v;
}
static inline uint32_t mmio_read32(uintptr_t addr) {
    return *(volatile uint32_t *)addr;
}

#if defined(UART_16550)
#define UART_THR 0x00
#define UART_RBR 0x00
#define UART_LSR 0x14 /* register 5 << reg-shift 2 */
#define LSR_DR (1u << 0)
#define LSR_THRE (1u << 5)
#define LSR_TEMT (1u << 6)
static void uart_putc_raw(char c) {
    while (!(mmio_read32(UART_BASE + UART_LSR) & LSR_THRE)) {
    }
    mmio_write32(UART_BASE + UART_THR, (uint8_t)c);
}
static int uart_getc_nonblock(void) {
    return (mmio_read32(UART_BASE + UART_LSR) & LSR_DR) ? (int)(mmio_read32(UART_BASE + UART_RBR) & 0xff)
                                                        : -1;
}
static void uart_flush(void) {
    while (!(mmio_read32(UART_BASE + UART_LSR) & LSR_TEMT)) {
    }
}
#elif defined(UART_PL011)
#define UART_DR 0x00
#define UART_FR 0x18
#define FR_RXFE (1u << 4)
#define FR_TXFF (1u << 5)
#define FR_BUSY (1u << 3)
static void uart_putc_raw(char c) {
    while (mmio_read32(UART_BASE + UART_FR) & FR_TXFF) {
    }
    mmio_write32(UART_BASE + UART_DR, (uint8_t)c);
}
static int uart_getc_nonblock(void) {
    return (mmio_read32(UART_BASE + UART_FR) & FR_RXFE) ? -1 : (int)(mmio_read32(UART_BASE + UART_DR) & 0xff);
}
static void uart_flush(void) {
    while (mmio_read32(UART_BASE + UART_FR) & FR_BUSY) {
    }
}
#endif

static void out_c(char c) {
    uart_putc_raw(c);
    report_putc(c);
}

static void puts_(const char *s) {
    for (; *s; s++) {
        if (*s == '\n') uart_putc_raw('\r');
        out_c(*s);
    }
}

static void put_hex(uint64_t v) {
    puts_("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        out_c("0123456789abcdef"[(v >> shift) & 0xf]);
}

static void put_dec(uint64_t v) {
    char buf[21];
    int i = 20;
    buf[i] = '\0';
    do {
        buf[--i] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    puts_(&buf[i]);
}

static void put_sdec(int64_t v) {
    if (v < 0) {
        out_c('-');
        put_dec((uint64_t)(-(v + 1)) + 1);
    } else {
        put_dec((uint64_t)v);
    }
}

/* ---- PSCI over SMC (SMCCC: x4-x17 may be clobbered by pre-1.1 firmware) ---- */

static int64_t psci_call(uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3) {
    register uint64_t x0 __asm__("x0") = fid;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                     :
                     : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16",
                       "x17", "memory");
    return (int64_t)x0;
}

/* ---- Time ---- */

static uint64_t now_ticks(void) {
    __asm__ volatile("isb" ::: "memory");
    return READ_SYSREG(cntpct_el0);
}

/* ---- FDT memory map: /memory banks, memreserve entries, /reserved-memory regions ---- */

static uint32_t be32(const volatile uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint64_t be64(const volatile uint8_t *p) {
    return ((uint64_t)be32(p) << 32) | be32(p + 4);
}

static int name_is(const volatile uint8_t *s, const char *want, int allow_unit) {
    for (; *want; s++, want++)
        if (*s != (uint8_t)*want) return 0;
    return *s == '\0' || (allow_unit && *s == '@');
}

static uint64_t read_cells(const volatile uint8_t *p, uint32_t cells) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < cells; i++)
        v = (v << 32) | be32(p + 4 * i);
    return v;
}

static void put_fdt_str(const volatile uint8_t *s, uint32_t max_len) {
    for (uint32_t i = 0; i < max_len && s[i]; i++)
        out_c((char)s[i]);
}

static void put_range(uint64_t base, uint64_t size) {
    puts_(" base=");
    put_hex(base);
    puts_(" size=");
    put_hex(size);
    puts_(" end=");
    put_hex(base + size);
}

static int cells_ok(uint32_t addr_cells, uint32_t size_cells) {
    return addr_cells >= 1 && addr_cells <= 2 && size_cells >= 1 && size_cells <= 2;
}

#define FDT_MAGIC 0xd00dfeedu
#define FDT_BEGIN_NODE 1u
#define FDT_END_NODE 2u
#define FDT_PROP 3u
#define FDT_NOP 4u
#define FDT_END 9u
#define FDT_MAX_SIZE (2u << 20)
#define FDT_MAX_MEMRESERVE 64u
#define FDT_NAME_MAX 64u
#define RSV_MAX_RANGES 4u

static void print_memreserve(const volatile uint8_t *fdt, uint32_t total) {
    const uint32_t off = be32(fdt + 16);
    uint32_t n = 0;
    for (; n < FDT_MAX_MEMRESERVE && off <= total - 16 && 16 * n <= total - 16 - off; n++) {
        const uint64_t base = be64(fdt + off + 16 * n), size = be64(fdt + off + 16 * n + 8);
        if (base == 0 && size == 0) break;
        puts_("M1 memreserve ");
        put_dec(n);
        puts_(":");
        put_range(base, size);
        puts_("\n");
    }
    puts_("M1 memreserve entries=");
    put_dec(n);
    puts_("\n");
}

/* One /reserved-memory child, printed when its node ends (no-map may follow reg). */
struct rsv_region {
    const volatile uint8_t *name;
    uint64_t base[RSV_MAX_RANGES], size[RSV_MAX_RANGES];
    uint32_t ranges, more_ranges, no_map, has_dynamic_size;
    uint64_t dynamic_size;
};

static void print_rsv_region(const struct rsv_region *r) {
    for (uint32_t i = 0; i < r->ranges; i++) {
        puts_("M1 reserved ");
        put_fdt_str(r->name, FDT_NAME_MAX);
        puts_(":");
        put_range(r->base[i], r->size[i]);
        puts_(r->no_map ? " no-map\n" : "\n");
    }
    if (r->more_ranges) {
        puts_("M1 reserved ");
        put_fdt_str(r->name, FDT_NAME_MAX);
        puts_(": ");
        put_dec(r->more_ranges);
        puts_(" more ranges not shown\n");
    }
    if (r->ranges == 0) {
        puts_("M1 reserved ");
        put_fdt_str(r->name, FDT_NAME_MAX);
        if (r->has_dynamic_size) {
            puts_(": dynamic size=");
            put_hex(r->dynamic_size);
        } else {
            puts_(": no reg or size");
        }
        puts_(r->no_map ? " no-map\n" : "\n");
    }
}

static void print_fdt_memory_map(uintptr_t fdt_pa) {
    puts_("M1 fdt=");
    put_hex(fdt_pa);
    if (fdt_pa == 0 || (fdt_pa & 7)) {
        puts_(" (none or misaligned, skipped)\n");
        return;
    }
    const volatile uint8_t *fdt = (const volatile uint8_t *)fdt_pa;
    const uint32_t total = be32(fdt + 4), off_struct = be32(fdt + 8), off_strings = be32(fdt + 12);
    const uint32_t size_struct = be32(fdt + 36);
    if (be32(fdt) != FDT_MAGIC || total < 40 || total > FDT_MAX_SIZE || off_struct >= total ||
        off_strings >= total || size_struct > total - off_struct) {
        puts_(" (bad FDT header, skipped)\n");
        return;
    }
    puts_(" size=");
    put_dec(total);
    puts_("\n");
    print_memreserve(fdt, total);

    /* /memory uses the root's cells; /reserved-memory children use that node's, else the root's. */
    uint32_t addr_cells = 2, size_cells = 2, rsv_addr_cells = 2, rsv_size_cells = 2;
    uint32_t depth = 0, in_memory = 0, in_rsv = 0, in_rsv_child = 0, banks = 0, rsv_regions = 0;
    uint64_t total_bytes = 0;
    struct rsv_region region;
    region.ranges = 0;
    uint32_t pos = off_struct;
    const uint32_t end = off_struct + size_struct;
    while (pos + 4 <= end) {
        const uint32_t token = be32(fdt + pos);
        pos += 4;
        if (token == FDT_BEGIN_NODE) {
            const volatile uint8_t *name = fdt + pos;
            uint32_t len = 0;
            while (pos + len < end && name[len])
                len++;
            depth++;
            in_memory = depth == 2 && name_is(name, "memory", 1);
            if (depth == 2 && name_is(name, "reserved-memory", 0)) {
                in_rsv = 1;
                rsv_addr_cells = addr_cells;
                rsv_size_cells = size_cells;
            }
            if (in_rsv && depth == 3) {
                in_rsv_child = 1;
                region.name = name;
                region.ranges = region.more_ranges = region.no_map = region.has_dynamic_size = 0;
            }
            pos += (len + 4) & ~3u;
        } else if (token == FDT_END_NODE) {
            if (depth == 0) break;
            if (in_rsv_child && depth == 3) {
                print_rsv_region(&region);
                rsv_regions++;
                in_rsv_child = 0;
            }
            if (in_rsv && depth == 2) in_rsv = 0;
            depth--;
            in_memory = 0;
        } else if (token == FDT_PROP) {
            if (pos + 8 > end) break;
            const uint32_t len = be32(fdt + pos), nameoff = be32(fdt + pos + 4);
            const volatile uint8_t *val = fdt + pos + 8;
            if (len > end - pos - 8 || nameoff >= total - off_strings) break;
            const volatile uint8_t *pname = fdt + off_strings + nameoff;
            if (depth == 1 && len == 4 && name_is(pname, "#address-cells", 0)) addr_cells = be32(val);
            if (depth == 1 && len == 4 && name_is(pname, "#size-cells", 0)) size_cells = be32(val);
            if (in_rsv && depth == 2 && len == 4 && name_is(pname, "#address-cells", 0))
                rsv_addr_cells = be32(val);
            if (in_rsv && depth == 2 && len == 4 && name_is(pname, "#size-cells", 0))
                rsv_size_cells = be32(val);
            if (in_memory && name_is(pname, "reg", 0) && cells_ok(addr_cells, size_cells)) {
                const uint32_t entry = 4 * (addr_cells + size_cells);
                for (uint32_t o = 0; o + entry <= len; o += entry) {
                    const uint64_t base = read_cells(val + o, addr_cells);
                    const uint64_t size = read_cells(val + o + 4 * addr_cells, size_cells);
                    puts_("M1 memory bank ");
                    put_dec(banks++);
                    puts_(":");
                    put_range(base, size);
                    puts_("\n");
                    total_bytes += size;
                }
            }
            if (in_rsv_child && depth == 3) {
                if (name_is(pname, "no-map", 0)) region.no_map = 1;
                if (name_is(pname, "size", 0) && len == 4 * rsv_size_cells &&
                    cells_ok(rsv_addr_cells, rsv_size_cells)) {
                    region.has_dynamic_size = 1;
                    region.dynamic_size = read_cells(val, rsv_size_cells);
                }
                if (name_is(pname, "reg", 0) && cells_ok(rsv_addr_cells, rsv_size_cells)) {
                    const uint32_t entry = 4 * (rsv_addr_cells + rsv_size_cells);
                    for (uint32_t o = 0; o + entry <= len; o += entry) {
                        if (region.ranges == RSV_MAX_RANGES) {
                            region.more_ranges++;
                            continue;
                        }
                        region.base[region.ranges] = read_cells(val + o, rsv_addr_cells);
                        region.size[region.ranges] = read_cells(val + o + 4 * rsv_addr_cells, rsv_size_cells);
                        region.ranges++;
                    }
                }
            }
            pos += 8 + ((len + 3) & ~3u);
        } else if (token == FDT_NOP) {
            continue;
        } else {
            break; /* FDT_END or an unknown token */
        }
    }
    puts_("M1 memory banks=");
    put_dec(banks);
    puts_(" total_mib=");
    put_dec(total_bytes >> 20);
    puts_(" reserved_regions=");
    put_dec(rsv_regions);
    puts_("\n");
}

/* ---- Per-core register dump and M1 checks ---- */

static void print_reg(uint32_t slot, const char *name, uint64_t v) {
    puts_("M1 cpu");
    put_dec(slot);
    puts_(" ");
    puts_(name);
    puts_("=");
    put_hex(v);
    puts_("\n");
}

static const char *core_name(uint64_t midr) {
    if (((midr >> 24) & 0xff) != 0x41) return "unknown";
    switch ((midr >> 4) & 0xfff) {
    case 0xd05:
        return "Cortex-A55";
    case 0xd0b:
        return "Cortex-A76";
    default:
        return "Arm, unknown part";
    }
}

static int check(uint32_t slot, const char *what, int ok) {
    if (!ok) {
        puts_("M1 cpu");
        put_dec(slot);
        puts_(" FAIL ");
        puts_(what);
        puts_("\n");
    }
    return ok;
}

/* Returns 1 if every M1 exit criterion holds on this core. */
static int dump_and_check(uint32_t slot) {
    const uint64_t midr = READ_SYSREG(midr_el1), mpidr = READ_SYSREG(mpidr_el1);
    const uint64_t el = (READ_SYSREG(CurrentEL) >> 2) & 3;
    const uint64_t pfr0 = READ_SYSREG(id_aa64pfr0_el1), isar0 = READ_SYSREG(id_aa64isar0_el1);
    const uint64_t isar1 = READ_SYSREG(id_aa64isar1_el1),
                   isar2 = READ_SYSREG(S3_0_C0_C6_2); /* ID_AA64ISAR2_EL1 */
    const uint64_t mmfr0 = READ_SYSREG(id_aa64mmfr0_el1), cntfrq = READ_SYSREG(cntfrq_el0);

    puts_("M1 cpu");
    put_dec(slot);
    puts_(" mpidr=");
    put_hex(mpidr);
    puts_(" ");
    puts_(core_name(midr));
    puts_(" r");
    put_dec((midr >> 20) & 0xf);
    puts_("p");
    put_dec(midr & 0xf);
    puts_(" CurrentEL=");
    put_dec(el);
    puts_("\n");
    print_reg(slot, "MIDR_EL1", midr);
    print_reg(slot, "REVIDR_EL1", READ_SYSREG(revidr_el1));
    if (el >= 2) {
        print_reg(slot, "SCTLR_EL2", READ_SYSREG(sctlr_el2));
        print_reg(slot, "HCR_EL2", READ_SYSREG(hcr_el2));
    }
    print_reg(slot, "ID_AA64PFR0_EL1", pfr0);
    print_reg(slot, "ID_AA64PFR1_EL1", READ_SYSREG(id_aa64pfr1_el1));
    print_reg(slot, "ID_AA64ISAR0_EL1", isar0);
    print_reg(slot, "ID_AA64ISAR1_EL1", isar1);
    print_reg(slot, "ID_AA64ISAR2_EL1", isar2);
    print_reg(slot, "ID_AA64MMFR0_EL1", mmfr0);
    print_reg(slot, "ID_AA64MMFR1_EL1", READ_SYSREG(id_aa64mmfr1_el1));
    print_reg(slot, "ID_AA64MMFR2_EL1", READ_SYSREG(id_aa64mmfr2_el1));
    print_reg(slot, "CTR_EL0", READ_SYSREG(ctr_el0));
    print_reg(slot, "CLIDR_EL1", READ_SYSREG(clidr_el1));
    print_reg(slot, "CNTFRQ_EL0", cntfrq);

    static const uint8_t pa_bits[] = {32, 36, 40, 42, 44, 48, 52};
    const uint64_t parange = mmfr0 & 0xf, tgran16 = (mmfr0 >> 20) & 0xf, atomics = (isar0 >> 20) & 0xf;
    const uint64_t pac = ((isar1 >> 4) & 0xf) | ((isar1 >> 8) & 0xf) | ((isar1 >> 24) & 0xf) |
                         ((isar1 >> 28) & 0xf) | ((isar2 >> 12) & 0xf) | ((isar2 >> 8) & 0xf);
    puts_("M1 cpu");
    put_dec(slot);
    puts_(" decoded: pa_bits=");
    put_dec(parange < sizeof(pa_bits) ? pa_bits[parange] : 0);
    puts_(tgran16 ? " tgran16=yes" : " tgran16=no");
    puts_(pac ? " pac=present" : " pac=none");
    puts_(atomics >= 2 ? " lse=yes" : " lse=no");
    puts_(((pfr0 >> 24) & 0xf) ? " gic_sysreg=yes" : " gic_sysreg=no");
    puts_(" cntfrq_hz=");
    put_dec(cntfrq);
    puts_("\n");

    int ok = check(slot, "CurrentEL is not 2", el == 2);
    ok &= check(slot, "no 16 KiB translation granule (ID_AA64MMFR0_EL1.TGran16)", tgran16 != 0);
    ok &= check(slot, "pointer authentication present (expected none on this SoC)", pac == 0);
    ok &= check(slot, "no LSE atomics (ID_AA64ISAR0_EL1.Atomic < 2)", atomics >= 2);
    ok &= check(slot, "CNTFRQ_EL0 differs from the expected board timer rate", cntfrq == EXPECT_CNTFRQ);
    puts_("M1 cpu");
    put_dec(slot);
    puts_(ok ? " verdict=PASS\n" : " verdict=FAIL\n");
    return ok;
}

void secondary_main(uint64_t slot) {
    const int ok = dump_and_check((uint32_t)slot);
    slot_state[slot] = ok ? 1 : 2;
    __asm__ volatile("dsb sy" ::: "memory");
    psci_call(PSCI_CPU_OFF, 0, 0, 0); /* does not return on success */
}

static void reset_prompt(void) {
    puts_("M1 DONE. Send 'r' to reset the board (PSCI SYSTEM_RESET).\n");
    for (;;) {
        if (uart_getc_nonblock() == 'r') {
            puts_("M1 resetting\n");
            uart_flush();
            const int64_t rc = psci_call(PSCI_SYSTEM_RESET, 0, 0, 0);
            puts_("M1 SYSTEM_RESET returned ");
            put_sdec(rc);
            puts_("\n");
        }
    }
}

static void report_finish(void) {
    if (report_lost) {
        static const char note[] = "M1 report truncated: buffer full\n";
        for (const char *c = note; *c; c++)
            m1_report.text[report_len++] = *c;
    }
    static const char key[] = "m1len=0x";
    uint32_t i = 0;
    for (const char *c = key; *c; c++)
        m1_report.env[i++] = *c;
    for (int shift = 28; shift >= 0; shift -= 4)
        m1_report.env[i++] = "0123456789abcdef"[(report_len >> shift) & 0xf];
    m1_report.env[i++] = '\n';
    m1_report.env[i] = '\0';
    sync_image();
}

static void run_m1(uint64_t fdt_pa, const char *entered_by) {
    puts_("\nM1 hello-el2 board=" BOARD_NAME " image=");
    put_hex((uintptr_t)_start);
    puts_(" entered_by=");
    puts_(entered_by);
    puts_("\n");
    print_fdt_memory_map((uintptr_t)fdt_pa);

    const int64_t version = psci_call(PSCI_VERSION, 0, 0, 0);
    puts_("M1 psci version=");
    put_dec(((uint64_t)version >> 16) & 0xffff);
    puts_(".");
    put_dec((uint64_t)version & 0xffff);
    puts_(" cpu_on_feature=");
    put_sdec(psci_call(PSCI_FEATURES, PSCI_CPU_ON, 0, 0));
    puts_("\n");

    uint32_t cores = 1, passed = (uint32_t)dump_and_check(0);
    const uint64_t self = READ_SYSREG(mpidr_el1) & MPIDR_AFF_MASK;
    const uint64_t freq = READ_SYSREG(cntfrq_el0);
    const uint64_t timeout_ticks = (freq ? freq : EXPECT_CNTFRQ) / 1000 * SECONDARY_TIMEOUT_MS;
    uint32_t slot = 0;
    for (uint32_t i = 0; i < NUM_MPIDRS; i++) {
        const uint64_t target = secondary_mpidrs[i];
        if (target == self) continue;
        slot++;
        slot_state[slot] = 0;
        /* The started core owns the UART and the report until it reports, so nothing is printed between
         * CPU_ON and then. */
        puts_("M1 cpu_on mpidr=");
        put_hex(target);
        puts_(" slot=");
        put_dec(slot);
        puts_("\n");
        uart_flush();
        sync_image();
        const int64_t rc = psci_call(PSCI_CPU_ON, target, (uintptr_t)secondary_entry, slot);
        cores++;
        uint32_t state = 0;
        if (rc == 0) {
            const uint64_t start = now_ticks();
            while ((state = slot_state[slot]) == 0 && now_ticks() - start < timeout_ticks) {
                __asm__ volatile("dc civac, %0\n\tdsb sy" ::"r"(&slot_state[slot]) : "memory");
            }
        }
        sync_image(); /* drop stale lines: the core wrote the report and its state with caches off */
        puts_("M1 cpu_on slot=");
        put_dec(slot);
        puts_(" rc=");
        put_sdec(rc);
        puts_(rc != 0 ? " FAIL CPU_ON refused\n" : state == 0 ? " FAIL no report within timeout\n" : "\n");
        passed += state == 1;
    }
    puts_("M1 SUMMARY board=" BOARD_NAME " cores=");
    put_dec(cores);
    puts_(" pass=");
    put_dec(passed);
    puts_(" fail=");
    put_dec(cores - passed);
    puts_("\n");
}

void primary_main(uint64_t fdt_pa) {
    run_m1(fdt_pa, "booti");
    report_finish();
    reset_prompt();
}

static int parse_hex(const char *s, uint64_t *out) {
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    uint64_t v = 0;
    int digits = 0;
    for (; *s; s++, digits++) {
        const char c = *s;
        const int d = c >= '0' && c <= '9'   ? c - '0'
                      : c >= 'a' && c <= 'f' ? c - 'a' + 10
                      : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                             : -1;
        if (d < 0 || digits == 16) return 0;
        v = (v << 4) | (uint64_t)d;
    }
    *out = v;
    return digits > 0;
}

/* U-Boot `go <image> <fdt>`: argv[1] is the device tree address. Returns to U-Boot (start.S restores its
 * registers) with 0 once the report is complete, 1 if the device tree address is missing. */
int64_t go_main(int64_t argc, char *const argv[]) {
    uint64_t fdt_pa = 0;
    if (argc < 2 || !parse_hex(argv[1], &fdt_pa)) {
        puts_("\nM1 FAIL started by go without a device tree address: go <image> <fdt>\n");
        report_finish();
        return 1;
    }
    run_m1(fdt_pa, "go");
    puts_("M1 DONE. Returning to U-Boot.\n");
    uart_flush();
    report_finish();
    return 0;
}
