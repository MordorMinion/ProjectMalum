/* vma2_el2.c — 4-Core SMP EL2 Micro-Hypervisor for macOS 27.2.1 (26B131) vma2 on Cortex-A76
 *
 * Design invariants:
 *   - HCR_EL2.VM = 0 ALWAYS (zero Stage-2 overhead; native EL1 16 KiB hardware MMU).
 *   - On BCM2712 (TARGET_PI5), GIC-400 occasionally stops asserting physical nIRQ after early
 *     boot even while PPI 27 (ARM Virtual Timer) or an SGI is pending in GICC_HPPIR.
 *     We trap EL1 WFI/WFE (HCR_EL2.TWI|TWE) per-CPU and, when EL1 IRQs are unmasked and
 *     ISR_EL1.I == 0 with a real pending PPI 27 or SGI in GIC-400, pulse HCR_EL2.IMO|VI
 *     so EL1 enters its native sleh_irq handler. EL1 clears IMO|VI via HVC 0x77770007 on
 *     sleh_irq entry (or EL2 clears it immediately if a physical IRQ arrives first).
 */
#include <stdint.h>

#ifdef TARGET_PI5
#ifndef MALUM_UART_BASE
#define MALUM_UART_BASE 0x1c00030000ULL /* RP1 UART0; malum_pack.py --console */
#endif
#define UART_BASE MALUM_UART_BASE
#define GICD_BASE 0x107fff9000ULL
#define GICC_BASE 0x107fffa000ULL
#else
#ifndef MALUM_UART_BASE
#define MALUM_UART_BASE 0x09000000ULL /* QEMU virt PL011 */
#endif
#define UART_BASE MALUM_UART_BASE
#endif

/* Distance by which the kernel's whole physical layout (malum_pack.py) is moved up; malum_el2.ld and the
 * loader use the same value (boards/rk3588-common/pack_rk3588.py --high-memory). */
#ifndef MALUM_PA_SHIFT
#define MALUM_PA_SHIFT 0ULL
#endif
#ifndef MALUM_DRAM_END
#define MALUM_DRAM_END 0x200000000ULL
#endif
#define KERNEL_ENTRY_PA (MALUM_PA_SHIFT + 0x43004000ULL + (0x09ed0480ULL - 0x07004000ULL))
#define BOOT_ARGS_PA (MALUM_PA_SHIFT + 0x48280000ULL)
#define RAMDISK_PA (MALUM_PA_SHIFT + 0x48400000ULL) /* malum_pack.py RD_PA */
#define RAMDISK_STAGE_PA 0x08000000ULL              /* malum_pack.py INITRD_STAGE_PA */
#ifdef MALUM_MAX_CPUS
#define MAX_CPUS MALUM_MAX_CPUS /* RK3588 A76s run as CPUs 4..7 (boards/rk3588-common) */
#else
#define MAX_CPUS        4
#endif

#define HCR_IMO   (1ULL << 4)
#define HCR_VI    (1ULL << 7)
#define HCR_TWI   (1ULL << 13)
#define HCR_TWE   (1ULL << 14)
#define HCR_TSC   (1ULL << 19)
#define HCR_TIDCP (1ULL << 20)
#define HCR_RW    (1ULL << 31)

#define RAVYN_HVC_EL0_UNHANDLED   0x77770001ULL
#define RAVYN_HVC_EL0_TIER1       0x77770002ULL
#define RAVYN_HVC_BREADCRUMB      0x77770003ULL
#define RAVYN_HVC_TIMER_RELAY_ACK 0x77770007ULL

static volatile uint64_t g_cpu_entry[MAX_CPUS];
static volatile uint64_t g_cpu_ctx[MAX_CPUS];
static volatile uint64_t g_relay_hcr[MAX_CPUS];
static volatile uint32_t g_relay_active[MAX_CPUS];
static volatile uint64_t g_relay_pulses[MAX_CPUS];

#ifdef MALUM_RAMLOG_PA
/* Optional RAM log (boards without a serial console attached): every byte the stub prints is also
 * appended to the 1 MiB ring whose text starts at MALUM_RAMLOG_PA, with its u32 write index just below.
 * The kernel's console appends to the same ring through its cacheable mapping, so each access first
 * cleans and invalidates the line (the stub runs with the MMU off, non-cacheable). */
static inline void ramlog_line_civac(uintptr_t pa) {
    __asm__ volatile("dc civac, %0\n\tdsb sy" ::"r"(pa) : "memory");
}

static void ramlog_putc(char c) {
    const uintptr_t idx_pa = MALUM_RAMLOG_PA - 4u;
    ramlog_line_civac(idx_pa);
    const uint32_t i = *(volatile uint32_t *)idx_pa & 0xfffffu;
    const uintptr_t byte_pa = MALUM_RAMLOG_PA + i;
    ramlog_line_civac(byte_pa);
    *(volatile uint8_t *)byte_pa = (uint8_t)c;
    *(volatile uint32_t *)idx_pa = i + 1u;
    __asm__ volatile("dsb sy" ::: "memory");
    ramlog_line_civac(byte_pa);
    ramlog_line_civac(idx_pa);
}

/* Two cores appending to the ring together lose characters (both read the same write index). In SMP
 * bring-up the started core prints at once, so PSCI CPU_ON returns only once it has (bounded wait). */
static volatile uint32_t g_cpu_reported[MAX_CPUS];
#endif

static inline void uart_putc(char c) {
#ifdef MALUM_RAMLOG_PA
    ramlog_putc(c);
#endif
#ifdef MALUM_UART_16550
    /* DesignWare APB 16550 with 32-bit registers at a 4-byte stride (RK3588): THR +0x00, LSR +0x14;
     * wait for LSR.THRE (bit 5). */
    volatile uint32_t *thr = (volatile uint32_t *)(UART_BASE + 0x00);
    volatile uint32_t *lsr = (volatile uint32_t *)(UART_BASE + 0x14);
    while (!(*lsr & (1u << 5))) {
    }
    *thr = (uint32_t)(unsigned char)c;
#else
    volatile uint32_t *dr = (volatile uint32_t *)(UART_BASE + 0x00);
    volatile uint32_t *fr = (volatile uint32_t *)(UART_BASE + 0x18);
    while (*fr & (1u << 5)) {}
    *dr = (uint32_t)(unsigned char)c;
#endif
}

static void uart_puts(const char *s) {
    while (*s) {
        if (*s == '\n') uart_putc('\r');
        uart_putc(*s++);
    }
}

static void uart_hex(uint64_t v) {
    static const char h[] = "0123456789abcdef";
    uart_puts("0x");
    for (int i = 60; i >= 0; i -= 4) uart_putc(h[(v >> i) & 0xf]);
}

typedef struct {
    uint64_t x[31];
    uint64_t elr;
    uint64_t spsr;
} TrapFrame;

static uint32_t g_sysreg_logs = 0;
static uint32_t g_hvc_logs = 0;
static uint32_t g_t1_logs = 0;
static uint32_t g_unhandled_el0_logs = 0;

static inline uint64_t el2_current_cpu(void) {
    uint64_t vmpidr = 0;
    __asm__ volatile("mrs %0, vmpidr_el2" : "=r"(vmpidr));
    uint64_t cpu = vmpidr & 0xffULL;
    return (cpu < MAX_CPUS) ? cpu : 0ULL;
}

static inline void el2_relay_clear(uint64_t cpu) {
    if (g_relay_active[cpu]) {
        g_relay_active[cpu] = 0u;
        __asm__ volatile("msr hcr_el2, %0\nisb" :: "r"(g_relay_hcr[cpu]) : "memory");
    }
}

#if defined(MALUM_WDT_BASE) || defined(MALUM_EL2_HEARTBEAT_S) || defined(MALUM_EL2_MONITOR_PA)
#define EL2_TRAP_WFI 1
static inline uint64_t el2_cntpct(void) {
    uint64_t v = 0;
    __asm__ volatile("isb\nmrs %0, cntpct_el0" : "=r"(v));
    return v;
}

static inline uint64_t el2_cntfrq(void) {
    uint64_t v = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v ? v : 24000000ULL;
}

static uint64_t g_wfi_traps, g_sync_traps, g_last_wfi_elr, g_irq_traps, g_last_sync_esr, g_last_sync_elr,
    g_el2_t0;
#endif

#ifdef MALUM_WDT_BASE
/* Optional DesignWare watchdog keep-alive (RK3588 WDT_NS at 0xfeaf0000, armed by the boot script): the
 * stub restarts it on every trap until MALUM_WDT_DEADLINE_S seconds after entry, then stops, so the
 * board resets within one watchdog period of the deadline or of the kernel going quiet. WFI is trapped
 * (HCR_EL2.TWI) so that an idle kernel keeps feeding it. */
#ifndef MALUM_WDT_DEADLINE_S
#define MALUM_WDT_DEADLINE_S 300ULL
#endif
static uint64_t g_wdt_deadline;

static inline void el2_wdt_feed(void) {
    if (el2_cntpct() < g_wdt_deadline) *(volatile uint32_t *)(MALUM_WDT_BASE + 0x0c) = 0x76u; /* WDT_CRR */
}
#endif /* MALUM_WDT_BASE */

#if defined(EL2_TRAP_WFI) && !defined(TARGET_PI5)
/* Trapped WFI: wait at EL2 until an interrupt is pending for EL1 (ISR_EL1.I/F) or 2 ms pass. */
static void el2_wait_wfi(TrapFrame *tf) {
    if (g_wfi_traps++ == 0) {
        uart_puts("[EL2] first WFI trap at t_s=");
        uart_hex((el2_cntpct() - g_el2_t0) / el2_cntfrq());
        uart_puts(" elr=");
        uart_hex(tf->elr);
        uart_puts("\n");
    }
    g_last_wfi_elr = tf->elr;
    tf->elr += 4;
    const uint64_t start = el2_cntpct(), limit = el2_cntfrq() / 500ULL;
    do {
        uint64_t isr = 0;
        __asm__ volatile("mrs %0, isr_el1" : "=r"(isr));
        if (isr & 0xc0ULL) return;
        __asm__ volatile("yield");
    } while (el2_cntpct() - start < limit);
}
#endif

#ifdef MALUM_EL2_HEARTBEAT_S
/* Optional heartbeat for boards without a debugger: every MALUM_EL2_HEARTBEAT_S seconds (checked on each
 * trap) the stub prints what an idle or stuck kernel is waiting on: trap counts, the last WFI's PC, the
 * pending-interrupt summary, both EL1 timers, the CPU interface and, with MALUM_GICR_BASE/MALUM_GICD_BASE,
 * the boot core's redistributor (frame 0) and the distributor. */
#define SYSREG(name)                                                                                         \
    ({                                                                                                       \
        uint64_t v_;                                                                                         \
        __asm__ volatile("mrs %0, " name : "=r"(v_));                                                        \
        v_;                                                                                                  \
    })
static uint64_t g_hb_start, g_hb_next;

static void el2_hb_field(const char *name, uint64_t v) {
    uart_puts(name);
    uart_hex(v);
}

static void el2_heartbeat(const char *tag) {
    const uint64_t now = el2_cntpct();
    uart_puts(tag);
    el2_hb_field(" t_s=", (now - g_hb_start) / el2_cntfrq());
    el2_hb_field(" sync=", g_sync_traps);
    el2_hb_field(" wfi=", g_wfi_traps);
    el2_hb_field(" wfi_elr=", g_last_wfi_elr);
    el2_hb_field(" isr=", SYSREG("isr_el1"));
    uart_puts("\n[EL2 HB]  timers:");
    el2_hb_field(" cntv_ctl=", SYSREG("cntv_ctl_el0"));
    el2_hb_field(" cntv_cval-cnt=", SYSREG("cntv_cval_el0") - SYSREG("cntvct_el0"));
    el2_hb_field(" cntp_ctl=", SYSREG("cntp_ctl_el0"));
    el2_hb_field(" cntp_cval-cnt=", SYSREG("cntp_cval_el0") - now);
    uart_puts("\n[EL2 HB]  icc:");
    el2_hb_field(" pmr=", SYSREG("S3_0_C4_C6_0"));       /* ICC_PMR_EL1 */
    el2_hb_field(" igrpen1=", SYSREG("S3_0_C12_C12_7")); /* ICC_IGRPEN1_EL1 */
    el2_hb_field(" ctlr=", SYSREG("S3_0_C12_C12_4"));    /* ICC_CTLR_EL1 */
    el2_hb_field(" rpr=", SYSREG("S3_0_C12_C11_3"));     /* ICC_RPR_EL1 */
    el2_hb_field(" hppir1=", SYSREG("S3_0_C12_C12_2"));  /* ICC_HPPIR1_EL1 */
#ifdef MALUM_GICR_BASE
    {
        volatile uint32_t *rd = (volatile uint32_t *)MALUM_GICR_BASE;
        volatile uint32_t *sgi = (volatile uint32_t *)(MALUM_GICR_BASE + 0x10000ULL);
        uart_puts("\n[EL2 HB]  gicr0:");
        el2_hb_field(" typer=", ((uint64_t)rd[0x0c / 4] << 32) | rd[0x08 / 4]);
        el2_hb_field(" waker=", rd[0x14 / 4]);
        el2_hb_field(" igroupr0=", sgi[0x080 / 4]);
        el2_hb_field(" isenabler0=", sgi[0x100 / 4]);
        el2_hb_field(" ispendr0=", sgi[0x200 / 4]);
        el2_hb_field(" isactiver0=", sgi[0x300 / 4]);
    }
#endif
#ifdef MALUM_GICD_BASE
    el2_hb_field(" gicd_ctlr=", *(volatile uint32_t *)MALUM_GICD_BASE);
#endif
    uart_puts("\n");
}

static void el2_heartbeat_tick(void) {
    const uint64_t now = el2_cntpct();
    if (now < g_hb_next) return;
    g_hb_next = now + MALUM_EL2_HEARTBEAT_S * el2_cntfrq();
    el2_heartbeat("[EL2 HB]");
}
#endif /* MALUM_EL2_HEARTBEAT_S */

#ifdef MALUM_EL2_MONITOR_PA
/* Optional monitor core, for boards without a debugger. el2_main starts one spare core (MALUM_MON_MPIDR) with
 * PSCI CPU_ON at EL2; it never enters the kernel. Every MALUM_MON_PERIOD_S seconds (ten times that after
 * MALUM_MON_FAST_S) it appends one line to its own NUL-terminated text log at MALUM_EL2_MONITOR_PA: the stub's
 * trap counters, the boot core's PC sampled through its CoreSight PMU block (PMPCSR, when MALUM_MON_CSPMU_PA
 * and MALUM_MON_DEBUG_PA are given) and the boot core's GIC redistributor state. A fault on the monitor core
 * is logged by its own vectors (malum_el2.S); sampling then continues without the CoreSight reads. */
#define MON_EDPRSR 0x314u
#define MON_PMPCSR 0x200u
#ifndef MALUM_MON_CORESIGHT_AFTER_S
#define MALUM_MON_CORESIGHT_AFTER_S                                                                          \
    30u /* a gated CoreSight block may hang the bus: sample without it first */
#endif
static uint32_t g_mon_pos, g_mon_faults, g_mon_gic_dumps;
#if defined(MALUM_MON_CSPMU_PA) && defined(MALUM_MON_DEBUG_PA)
static uint32_t g_mon_ids_done;
#endif
static uint64_t g_mon_t0;

static void mon_putc(char c) {
    if (g_mon_pos + 1u >= MALUM_MON_LOG_BYTES) return;
    const uintptr_t pa = MALUM_EL2_MONITOR_PA + g_mon_pos++;
    *(volatile char *)pa = c;
    __asm__ volatile("dsb sy\ndc civac, %0\ndsb sy" ::"r"(pa) : "memory");
}

static void mon_puts(const char *str) {
    while (*str)
        mon_putc(*str++);
}

static void mon_hex(uint64_t v) {
    int shift = 60;
    mon_puts("0x");
    while (shift > 0 && ((v >> shift) & 0xfULL) == 0)
        shift -= 4;
    for (; shift >= 0; shift -= 4)
        mon_putc("0123456789abcdef"[(v >> shift) & 0xfULL]);
}

static void mon_field(const char *name, uint64_t v) {
    mon_puts(name);
    mon_hex(v);
}

static inline uint32_t mon_rd32(uintptr_t pa) {
    return *(volatile uint32_t *)pa;
}

static inline uint64_t mon_rd64(const uint64_t *p) {
    return *(volatile const uint64_t *)p;
}

#ifdef MALUM_MON_FORCE_GROUP1
#ifndef MALUM_MON_FORCE_FRAMES /* redistributor frames to keep in Group 1, MALUM_MON_FORCE_STRIDE bytes apart */
#define MALUM_MON_FORCE_FRAMES 1u
#define MALUM_MON_FORCE_STRIDE 0u
#endif
#endif

#if (defined(MALUM_MON_CSPMU_PA) && defined(MALUM_MON_DEBUG_PA)) || defined(MALUM_MON_FORCE_GROUP1)
static void mon_delay_ticks(uint64_t ticks) {
    const uint64_t start = el2_cntpct();
    while (el2_cntpct() - start < ticks)
        __asm__ volatile("yield");
}
#endif

#if defined(MALUM_MON_CSPMU_PA) && defined(MALUM_MON_DEBUG_PA)

/* 64 PMPCSR samples a few microseconds apart; prints up to 6 distinct values with their counts. */
static void mon_sample_pc(void) {
    uint64_t pc[6] = {0};
    uint32_t count[6] = {0}, distinct = 0, other = 0, powered_down = 0;
    for (uint32_t i = 0; i < 64; ++i) {
        if ((mon_rd32(MALUM_MON_DEBUG_PA + MON_EDPRSR) & 1u) == 0) {
            powered_down++;
            continue;
        }
        const uint64_t lo = mon_rd32(MALUM_MON_CSPMU_PA + MON_PMPCSR);
        const uint64_t v = ((uint64_t)mon_rd32(MALUM_MON_CSPMU_PA + MON_PMPCSR + 4u) << 32) | lo;
        uint32_t k = 0;
        while (k < distinct && pc[k] != v)
            k++;
        if (k < distinct) {
            count[k]++;
        } else if (distinct < 6u) {
            pc[distinct] = v;
            count[distinct++] = 1u;
        } else {
            other++;
        }
        mon_delay_ticks(13u + (i * 7u) % 41u);
    }
    mon_puts(" pc:");
    for (uint32_t k = 0; k < distinct; ++k) {
        mon_putc(' ');
        mon_hex(pc[k]);
        mon_putc('*');
        mon_hex(count[k]);
    }
    if (other) mon_field(" other*", other);
    if (powered_down) mon_field(" pd*", powered_down);
}
#endif

#if defined(MALUM_GICD_BASE) && defined(MALUM_GICR_BASE)
#define MON_ACTIVE_SCANS 2048u
/* Interrupt registers of words 1.. (SPIs) that GICD_TYPER.ITLinesNumber says exist, at most 32. */
static uint32_t mon_gicd_words(void) {
    const uint32_t n = (mon_rd32(MALUM_GICD_BASE + 0x4u) & 0x1fu) + 1u;
    return n > 32u ? 32u : n;
}

static uint32_t mon_ctz(uint32_t v) {
    uint32_t n = 0;
    while (!(v & 1u)) {
        v >>= 1;
        n++;
    }
    return n;
}

/* " name: id id ..." for the set bits of a GICD bitmap register (SPIs only). */
static void mon_spi_list(const char *name, uint32_t off) {
    mon_puts(name);
    for (uint32_t w = 1; w < mon_gicd_words(); ++w)
        for (uint32_t bits = mon_rd32(MALUM_GICD_BASE + off + 4u * w); bits; bits &= bits - 1u) {
            mon_putc(' ');
            mon_hex(32u * w + mon_ctz(bits));
        }
}

/* Configuration of both GIC parts; pending SPIs with priority, group and route. */
static void mon_gic_dump(const char *when) {
    const uintptr_t sgi = MALUM_GICR_BASE + 0x10000u;
    mon_puts("[MON] gic ");
    mon_puts(when);
    mon_field(": gicd typer=", mon_rd32(MALUM_GICD_BASE + 0x4u));
    mon_field(" ctlr=", mon_rd32(MALUM_GICD_BASE));
    mon_field(" gicr ctlr=", mon_rd32(MALUM_GICR_BASE));
    mon_field(" aff=", mon_rd32(MALUM_GICR_BASE + 0xcu)); /* GICR_TYPER[63:32]: this frame's MPIDR affinity */
    mon_field(" igroupr0=", mon_rd32(sgi + 0x80u));
    mon_field(" igrpmodr0=", mon_rd32(sgi + 0xd00u));
    mon_field(" icfgr0=", mon_rd32(sgi + 0xc00u));
    mon_field(" icfgr1=", mon_rd32(sgi + 0xc04u));
    mon_field(" isenabler0=", mon_rd32(sgi + 0x100u));
    mon_field(" prio24_27=", mon_rd32(sgi + 0x400u + 24u));
    mon_field(" prio28_31=", mon_rd32(sgi + 0x400u + 28u));
    mon_spi_list("\n[MON]  spi enabled:", 0x100u);
    mon_puts("\n[MON]  spi pending (id/prio/group/route):");
    for (uint32_t w = 1; w < mon_gicd_words(); ++w)
        for (uint32_t bits = mon_rd32(MALUM_GICD_BASE + 0x200u + 4u * w); bits; bits &= bits - 1u) {
            const uint32_t id = 32u * w + mon_ctz(bits);
            mon_putc(' ');
            mon_hex(id);
            mon_putc('/');
            mon_hex((mon_rd32(MALUM_GICD_BASE + 0x400u + (id & ~3u)) >> (8u * (id & 3u))) & 0xffu);
            mon_putc('/');
            mon_hex((mon_rd32(MALUM_GICD_BASE + 0x80u + 4u * w) >> (id & 31u)) & 1u);
            mon_putc('/');
            mon_hex(mon_rd32(MALUM_GICD_BASE + 0x6000u + 8u * id));
        }
    mon_spi_list("\n[MON]  spi active:", 0x300u);
    mon_putc('\n');
}

/* Which interrupt is being handled: MON_ACTIVE_SCANS quick scans of every active bit (SGI/PPI in the
 * boot core's GICR frame, SPIs in GICD), up to 8 INTIDs with how many scans saw each. */
static void mon_sample_gic(void) {
    const uint32_t words = mon_gicd_words();
    uint32_t id[8] = {0}, count[8] = {0}, distinct = 0, idle = 0, other = 0;
    for (uint32_t scan = 0; scan < MON_ACTIVE_SCANS; ++scan) {
        uint32_t seen = 0;
        for (uint32_t w = 0; w < words; ++w) {
            uint32_t bits =
                w == 0 ? mon_rd32(MALUM_GICR_BASE + 0x10300u) : mon_rd32(MALUM_GICD_BASE + 0x300u + 4u * w);
            for (; bits; bits &= bits - 1u) {
                const uint32_t intid = 32u * w + mon_ctz(bits);
                uint32_t k = 0;
                seen = 1u;
                while (k < distinct && id[k] != intid)
                    k++;
                if (k < distinct) {
                    count[k]++;
                } else if (distinct < 8u) {
                    id[distinct] = intid;
                    count[distinct++] = 1u;
                } else {
                    other++;
                }
            }
        }
        if (!seen) idle++;
    }
    mon_puts(" active:");
    for (uint32_t k = 0; k < distinct; ++k) {
        mon_putc(' ');
        mon_hex(id[k]);
        mon_putc('*');
        mon_hex(count[k]);
    }
    mon_field(" none*", idle);
    if (other) mon_field(" other*", other);
    mon_spi_list(" spi_pend:", 0x200u);
}
#endif

static void mon_sample(void) {
    const uint64_t t_s = (el2_cntpct() - g_mon_t0) / el2_cntfrq();
#if defined(MALUM_MON_CSPMU_PA) && defined(MALUM_MON_DEBUG_PA)
    const int coresight = g_mon_faults == 0 && t_s >= MALUM_MON_CORESIGHT_AFTER_S;
    if (coresight && !g_mon_ids_done) {
        g_mon_ids_done = 1u;
        mon_field("[MON] boot core debug=", MALUM_MON_DEBUG_PA);
        mon_field(" cspmu=", MALUM_MON_CSPMU_PA);
        mon_puts(": reading ID registers\n");
        mon_field("[MON] eddevid=", mon_rd32(MALUM_MON_DEBUG_PA + 0xfc8u));
        mon_field(" eddevid1=", mon_rd32(MALUM_MON_DEBUG_PA + 0xfc4u));
        mon_field(" edprsr=", mon_rd32(MALUM_MON_DEBUG_PA + MON_EDPRSR));
        mon_field(" pmdevid=", mon_rd32(MALUM_MON_CSPMU_PA + 0xfc8u));
        mon_field(" pmcfgr=", mon_rd32(MALUM_MON_CSPMU_PA + 0xe00u));
        mon_putc('\n');
    }
#endif
#if defined(MALUM_GICD_BASE) && defined(MALUM_GICR_BASE)
    if (!g_mon_gic_dumps || (g_mon_gic_dumps == 1u && t_s >= 10u) || (g_mon_gic_dumps == 2u && t_s >= 60u)) {
        mon_gic_dump(g_mon_gic_dumps == 0 ? "before the kernel" : "kernel running");
        g_mon_gic_dumps++;
    }
#endif
    mon_field("t_s=", t_s);
    mon_field(" sync=", mon_rd64(&g_sync_traps));
    mon_field(" wfi=", mon_rd64(&g_wfi_traps));
    mon_field(" irq=", mon_rd64(&g_irq_traps));
    mon_field(" esr=", mon_rd64(&g_last_sync_esr));
    mon_field(" elr=", mon_rd64(&g_last_sync_elr));
    mon_field(" wfi_elr=", mon_rd64(&g_last_wfi_elr));
#ifdef MALUM_GICR_BASE
    mon_field(" gicr0 waker=", mon_rd32(MALUM_GICR_BASE + 0x14u));
    mon_field(" en=", mon_rd32(MALUM_GICR_BASE + 0x10100u));
    mon_field(" pend=", mon_rd32(MALUM_GICR_BASE + 0x10200u));
    mon_field(" act=", mon_rd32(MALUM_GICR_BASE + 0x10300u));
    mon_field(" prio27=", (mon_rd32(MALUM_GICR_BASE + 0x10400u + 24u) >> 24) & 0xffu);
#endif
#if defined(MALUM_GICD_BASE) && defined(MALUM_GICR_BASE)
    mon_sample_gic();
#endif
#if defined(MALUM_MON_CSPMU_PA) && defined(MALUM_MON_DEBUG_PA)
    if (coresight) mon_sample_pc();
#endif
    mon_putc('\n');
}

void el2_monitor_fault(uint64_t esr, uint64_t elr, uint64_t far);
void el2_monitor_fault(uint64_t esr, uint64_t elr, uint64_t far) {
    g_mon_faults++;
    mon_field("[MON] fault esr=", esr);
    mon_field(" elr=", elr);
    mon_field(" far=", far);
    mon_puts(g_mon_faults < 4u ? "; continuing without CoreSight reads\n" : "; monitor stops\n");
    if (g_mon_faults >= 4u)
        for (;;)
            __asm__ volatile("wfe");
}

void el2_monitor_main(void);
void el2_monitor_main(void) {
    if (g_mon_faults == 0) {
        uint64_t mpidr = 0;
        __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
        mon_puts("MALUM MONITOR v1\n[MON] core");
        mon_field(" mpidr=", mpidr);
        mon_field(" period_s=", MALUM_MON_PERIOD_S);
        mon_putc('\n');
    }
    uint64_t next = el2_cntpct();
    for (;;) {
        while (el2_cntpct() < next) {
#ifdef MALUM_MON_FORCE_GROUP1
            /* Test aid for QEMU, whose GIC runs with security disabled: every millisecond, undo the kernel's
             * Group 0 setting of PPIs 25..30, as a GIC with security enabled ignores it (RK3588 + TF-A). */
            for (uint32_t f = 0; f < MALUM_MON_FORCE_FRAMES; ++f)
                *(volatile uint32_t *)(MALUM_GICR_BASE + f * MALUM_MON_FORCE_STRIDE + 0x10080u) = 0xffffffffu;
            mon_delay_ticks(el2_cntfrq() / 1000u);
#else
            __asm__ volatile("yield");
#endif
        }
        mon_sample();
        const uint64_t elapsed_s = (el2_cntpct() - g_mon_t0) / el2_cntfrq();
        next += (elapsed_s < MALUM_MON_FAST_S ? 1u : 10u) * MALUM_MON_PERIOD_S * el2_cntfrq();
    }
}

#endif /* MALUM_EL2_MONITOR_PA */

#ifdef TARGET_PI5
static inline uint64_t read_cntpct(void) {
    uint64_t v = 0;
    __asm__ volatile("isb\nmrs %0, cntpct_el0" : "=r"(v));
    return v;
}

static inline uint64_t read_cntfrq(void) {
    uint64_t v = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

static inline uint64_t read_cntv_ctl(void) {
    uint64_t v = 0;
    __asm__ volatile("mrs %0, cntv_ctl_el0" : "=r"(v));
    return v;
}

static inline uint64_t read_isr_el1(void) {
    uint64_t v = 0;
    __asm__ volatile("mrs %0, isr_el1" : "=r"(v));
    return v;
}

#define RAVYN_HVC_SPI_RELAY_SET 0x77770008ULL
#define SPI_RELAY_WORDS 16u
static volatile uint32_t g_spi_relay_mask[SPI_RELAY_WORDS];

/* Returns 1 when GIC-400 has a genuine pending PPI 27 (vtimer), SGI (0..15),
 * or registered SPI (e.g. RP1 MIP0 MSI-X) on this core while physical nIRQ
 * (ISR_EL1.I) is not being asserted. */
static inline int el2_gic_needs_relay(void) {
    if ((read_isr_el1() & 0x80ULL) != 0ULL) {
        return 0;
    }
    volatile uint32_t *gicc = (volatile uint32_t *)GICC_BASE;
    uint32_t hppir = gicc[0x018 / 4] & 0x3ffu;
    if (hppir == 27u) {
        return ((read_cntv_ctl() & 7ULL) == 5ULL) ? 1 : 0;
    }
    if (hppir < 16u) {
        return 1;
    }
    if (hppir >= 32u && hppir < (SPI_RELAY_WORDS * 32u)) {
        if ((g_spi_relay_mask[hppir >> 5] & (1u << (hppir & 31u))) != 0u) {
            return 1;
        }
    }
    return 0;
}

static volatile uint64_t g_wfx_traps[MAX_CPUS];

static void el2_handle_wfx(TrapFrame *tf, uint32_t iss) {
    tf->elr += 4;
    uint64_t cpu = el2_current_cpu();
    g_wfx_traps[cpu]++;
    if (g_relay_active[cpu]) {
        return;
    }

    const int is_wfe = ((iss & 1u) != 0u);
    const int is_idle_wfe = ((tf->spsr & 0xFu) != 0u) && ((tf->spsr & 0x80u) != 0u);
    uint64_t freq = read_cntfrq();
    if (freq == 0ULL) freq = 54000000ULL;
    uint64_t start = read_cntpct();
    /* 0 us for EL0/IRQ-enabled WFE locks, 5 us for EL1 IRQ-masked WFE, 2 ms for WFI */
    uint64_t limit = !is_wfe ? (freq / 500ULL) : (is_idle_wfe ? (freq / 200000ULL) : 0ULL);

    do {
        if ((read_isr_el1() & 0x80ULL) != 0ULL) {
            return; /* Real physical IRQ arrived; let EL1 take it natively. */
        }
        if (el2_gic_needs_relay()) {
            g_relay_active[cpu] = 1u;
            g_relay_pulses[cpu]++;
            __asm__ volatile("msr hcr_el2, %0\nisb"
                             :: "r"(g_relay_hcr[cpu] | HCR_IMO | HCR_VI) : "memory");
            return;
        }
        if (limit == 0ULL) return;
        __asm__ volatile("yield");
    } while ((read_cntpct() - start) < limit);
}
#endif /* TARGET_PI5 */

static void el2_setup_cpu(uint64_t cpu_id) {
    uint64_t midr = 0;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    uint64_t hcr = HCR_RW | HCR_TIDCP | HCR_TSC;
#ifdef TARGET_PI5
    /* Trap WFI & WFE so machine_idle() WFE relays GIC-400 IRQs, while el2_handle_wfx()
     * fast-paths EL0/IRQ-enabled WFE (0 us) and caps EL1 IRQ-masked WFE to 5 us! */
    hcr |= HCR_TWI | HCR_TWE; /* HCR_EL2.VM remains 0 ALWAYS */
#endif
#ifdef EL2_TRAP_WFI
    hcr |= HCR_TWI;
#endif
    if (cpu_id < MAX_CPUS) {
        g_relay_hcr[cpu_id] = hcr;
        g_relay_active[cpu_id] = 0u;
    }
    __asm__ volatile("msr hcr_el2, %0" :: "r"(hcr));
    __asm__ volatile("msr cnthctl_el2, %0" :: "r"(3ULL));
    __asm__ volatile("msr cntvoff_el2, %0" :: "r"(0ULL));
    __asm__ volatile("msr cptr_el2, %0" :: "r"(0x33ffULL));
    __asm__ volatile("msr vpidr_el2, %0" :: "r"(midr));
    __asm__ volatile("msr vmpidr_el2, %0" :: "r"(0x80000000ULL | cpu_id));
#ifdef TARGET_PI5
    /* Enable this core's banked GIC-400 Distributor PPI 27 (vtimer) + SGIs 0..15 & CPU interface
     * so ALL 4 Cortex-A76 cores receive live 54 MHz timer IRQs and IPIs immediately! */
    volatile uint32_t *gicd = (volatile uint32_t *)GICD_BASE;
    volatile uint32_t *gicc = (volatile uint32_t *)GICC_BASE;
    gicd[0x080 / 4] = 0xffffffffu;   /* GICD_IGROUPR0 = Group 1 (NS) */
    for (uint32_t i = 0; i < 8u; ++i) gicd[(0x400 / 4) + i] = 0u;
    gicd[0x100 / 4] = 0x0800ffffu;   /* GICD_ISENABLER0 = SGIs 0..15 + PPI 27 */
    gicc[0x008 / 4] = 3u;            /* GICC_BPR */
    gicc[0x004 / 4] = 0xffu;         /* GICC_PMR */
    gicc[0x000 / 4] = 7u;            /* GICC_CTLR = EnableGrp0 | EnableGrp1 (FIQEn=0) */
    __asm__ volatile("dsb sy\nisb" ::: "memory");
#endif
    uint64_t pfr0 = 0;
    __asm__ volatile("mrs %0, id_aa64pfr0_el1" : "=r"(pfr0));
    if (((pfr0 >> 24) & 0xfULL) != 0ULL) {
        /* GICv3 system register interface present */
        __asm__ volatile("msr S3_4_C12_C9_5, %0" :: "r"(0xfULL)); /* ICC_SRE_EL2 */
        __asm__ volatile("msr S3_4_C12_C11_0, %0" :: "r"(0ULL));  /* ICH_HCR_EL2 */
    }
    __asm__ volatile("msr sctlr_el1, %0" :: "r"(0x30d00800ULL));
    __asm__ volatile("msr cpacr_el1, %0" :: "r"(3ULL << 20));
    __asm__ volatile("isb");
}

#if defined(TARGET_PI5) || defined(MALUM_SMP_FLUSH)
/* Clean physical address range [pa, pa+len) from CPU0's PIPT L1/L2/L3 caches to PoC
 * so secondary Cortex-A76 cores starting with SCTLR_EL1.M=0 (non-cacheable) see
 * CPU0's ResetHandlerData, CpuDataEntries, cpu_data_t, const_boot_args, and cpu_ttep! */
static void el2_clean_poc_range(uint64_t pa, uint64_t len) {
    uint64_t p = pa & ~63ULL;
    uint64_t end = pa + len;
    while (p < end) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
        p += 64ULL;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void el2_flush_xnu_smp_handoff(void) {
    const uint64_t reset_data_pa = MALUM_PA_SHIFT + 0x43890000ULL;
    const uint64_t boot_args_pa = MALUM_PA_SHIFT + 0x438a4c40ULL;
    const uint64_t boot_pt_pa = MALUM_PA_SHIFT + 0x438a8000ULL;
    const uint64_t cpu_ttep_pa = MALUM_PA_SHIFT + 0x43930000ULL;

    el2_clean_poc_range(reset_data_pa, 0x100ULL);
    el2_clean_poc_range(boot_args_pa,  0x1000ULL);
    el2_clean_poc_range(boot_pt_pa,    0x20000ULL);
    el2_clean_poc_range(cpu_ttep_pa,   0x100ULL);

    uint64_t entries_pa = *(volatile uint64_t *)(reset_data_pa + 8ULL);
    if (entries_pa >= 0x40000000ULL && entries_pa < MALUM_DRAM_END) {
        el2_clean_poc_range(entries_pa, 0x200ULL);
        for (uint32_t i = 0; i < 32u; ++i) {
            uint64_t cd_pa = *(volatile uint64_t *)(entries_pa + (uint64_t)i * 16ULL);
            if (cd_pa >= 0x40000000ULL && cd_pa < MALUM_DRAM_END) {
                el2_clean_poc_range(cd_pa, 0x1000ULL);
            }
        }
    }
}
#endif

extern void el2_secondary_trampoline(void);

#ifdef MALUM_RAMLOG_PA
static void el2_wait_reported(uint64_t cpu) {
    uint64_t frq = 0, start = 0, now = 0;
    __asm__ volatile("mrs %0, cntfrq_el0\nisb\nmrs %1, cntpct_el0" : "=r"(frq), "=r"(start));
    do {
        if (g_cpu_reported[cpu]) return;
        __asm__ volatile("yield\nisb\nmrs %0, cntpct_el0" : "=r"(now)::"memory");
    } while (now - start < frq / 10u); /* 100 ms */
    uart_puts("[EL2 SMP] no report within 100 ms from cpu=");
    uart_hex(cpu);
    uart_puts("\n");
}
#endif

static inline uint64_t psci_smc4(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

void el2_handle_unhandled(TrapFrame *tf);

void el2_handle_irq(TrapFrame *tf) {
#ifdef MALUM_WDT_BASE
    el2_wdt_feed();
#endif
#ifdef EL2_TRAP_WFI
    g_irq_traps++;
#endif
    uint64_t cpu = el2_current_cpu();
    if (g_relay_active[cpu]) {
        /* Physical IRQ arrived during the brief IMO|VI handoff window:
         * drop IMO|VI and return to EL1 so hardware delivers the IRQ natively. */
        el2_relay_clear(cpu);
        return;
    }
    el2_handle_unhandled(tf);
}

#ifdef MALUM_EL1_FATAL_HVC_IMM
/* Bring-up diagnostic (boards/rk3588-common/el1_fatal_report.py): the kernel's handler for an EL1 exception
 * taken before it has per-CPU data issues hvc #MALUM_EL1_FATAL_HVC_IMM instead of waiting forever. ESR_EL1,
 * ELR_EL1 and FAR_EL1 still describe that exception. Also prints the first EL2 traps, then parks the core. */
#define TRAP_HISTORY 16u
static uint64_t g_trap_esr[TRAP_HISTORY], g_trap_elr[TRAP_HISTORY], g_trap_x0[TRAP_HISTORY];
static uint32_t g_trap_count;

static void el2_hex32(uint32_t v) {
    static const char h[] = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4)
        uart_putc(h[(v >> i) & 0xfu]);
}

static void el2_kernel_words(uint64_t va) {
    /* Kernel VA to PA: VA - VIRT_BASE + PHYS_BASE (malum_pack); only inside the kernel image. */
    const uint64_t pa = va - 0xfffffe0006f04000ULL + 0x42f04000ULL + MALUM_PA_SHIFT;
    if (va < 0xfffffe0007004000ULL || va >= 0xfffffe000c000000ULL || (va & 3u)) return;
    uart_puts(" insn:");
    for (uint64_t a = pa - 8u; a <= pa + 8u; a += 4u) {
        uart_putc(a == pa ? '>' : ' ');
        el2_hex32(*(volatile uint32_t *)a);
    }
}

static void el2_report_el1_fatal(TrapFrame *tf) {
    uint64_t esr = 0, elr = 0, far = 0, spsr = 0, sp = 0, sctlr = 0, tpidr = 0, vbar = 0;
    __asm__ volatile("mrs %0, esr_el1" : "=r"(esr));
    __asm__ volatile("mrs %0, elr_el1" : "=r"(elr));
    __asm__ volatile("mrs %0, far_el1" : "=r"(far));
    __asm__ volatile("mrs %0, spsr_el1" : "=r"(spsr));
    __asm__ volatile("mrs %0, sp_el1" : "=r"(sp));
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    __asm__ volatile("mrs %0, tpidr_el1" : "=r"(tpidr));
    __asm__ volatile("mrs %0, vbar_el1" : "=r"(vbar));
    uart_puts("\n[EL2] EL1 FATAL before cpu data, cpu=");
    uart_hex(el2_current_cpu());
    uart_puts("\n[EL2]  esr_el1=");
    uart_hex(esr);
    uart_puts(" elr_el1=");
    uart_hex(elr);
    uart_puts(" far_el1=");
    uart_hex(far);
    uart_puts("\n[EL2]  spsr_el1=");
    uart_hex(spsr);
    uart_puts(" sp_el1=");
    uart_hex(sp);
    uart_puts(" sctlr_el1=");
    uart_hex(sctlr);
    uart_puts(" tpidr_el1=");
    uart_hex(tpidr);
    uart_puts(" vbar_el1=");
    uart_hex(vbar);
    uart_puts("\n[EL2] ");
    el2_kernel_words(elr);
    for (uint32_t i = 0; i < 31u; ++i) {
        if (i % 4u == 0u) uart_puts("\n[EL2] ");
        uart_puts(" x");
        if (i >= 10u) uart_putc((char)('0' + i / 10u));
        uart_putc((char)('0' + i % 10u));
        uart_putc('=');
        uart_hex(tf->x[i]);
    }
    uart_puts("\n[EL2]  traps before it:");
    for (uint32_t i = 0; i < g_trap_count && i < TRAP_HISTORY; ++i) {
        uart_puts("\n[EL2]   esr=");
        uart_hex(g_trap_esr[i]);
        uart_puts(" elr=");
        uart_hex(g_trap_elr[i]);
        uart_puts(" x0=");
        uart_hex(g_trap_x0[i]);
    }
    uart_puts("\n[EL2] parking this core\n");
    for (;;)
        __asm__ volatile("wfe");
}
#endif

void el2_handle_sync(TrapFrame *tf) {
    uint64_t esr = 0, far = 0;
    __asm__ volatile("mrs %0, esr_el2" : "=r"(esr));
    __asm__ volatile("mrs %0, far_el2" : "=r"(far));
    uint32_t ec  = (uint32_t)((esr >> 26) & 0x3f);
    uint32_t iss = (uint32_t)(esr & 0x1ffffff);
#ifdef MALUM_WDT_BASE
    el2_wdt_feed();
#endif
#ifdef EL2_TRAP_WFI
    g_sync_traps++;
    g_last_sync_esr = esr;
    g_last_sync_elr = tf->elr;
#endif
#ifdef MALUM_EL2_HEARTBEAT_S
    el2_heartbeat_tick();
#endif
#ifdef MALUM_EL1_FATAL_HVC_IMM
    if (ec == 0x16u && (iss & 0xffffu) == MALUM_EL1_FATAL_HVC_IMM) el2_report_el1_fatal(tf);
    if (ec != 0x01u && g_trap_count < TRAP_HISTORY) {
        g_trap_esr[g_trap_count] = esr;
        g_trap_elr[g_trap_count] = tf->elr;
        g_trap_x0[g_trap_count] = tf->x[0];
        g_trap_count++;
    }
#endif
#if defined(EL2_TRAP_WFI) && !defined(TARGET_PI5)
    if (ec == 0x01u) {
        el2_wait_wfi(tf);
        return;
    }
#endif

#ifdef TARGET_PI5
    if (ec == 0x01u) {
        el2_handle_wfx(tf, iss);
        return;
    }
#endif

    if (ec == 0x18u) {
        uint32_t is_read = iss & 1u;
        uint32_t rt      = (iss >> 5) & 31u;
        if (g_sysreg_logs < 24) {
            g_sysreg_logs++;
            uart_puts("[EL2 SYSREG] ");
            uart_puts(is_read ? "MRS " : "MSR ");
            uart_hex(iss); uart_puts(" @ "); uart_hex(tf->elr); uart_puts("\n");
        }
        if (is_read && rt < 31) tf->x[rt] = 0;
        tf->elr += 4;
        return;
    }

    if (ec == 0x16u || ec == 0x17u) {
        uint64_t fid = tf->x[0];
        if (fid == RAVYN_HVC_TIMER_RELAY_ACK) {
            el2_relay_clear(el2_current_cpu());
            tf->x[0] = 0ULL;
        } else if (fid == 0xc4000003ULL) {
            /* PSCI_CPU_ON(target_mpidr, entry_pa, context_id) */
            uint64_t target = tf->x[1] & 0xffULL;
            uint64_t entry  = tf->x[2];
            uint64_t ctx    = tf->x[3];
            uart_puts("[EL2 SMP] PSCI_CPU_ON cpu="); uart_hex(target);
            uart_puts(" entry="); uart_hex(entry);
            uart_puts(" ctx="); uart_hex(ctx); uart_puts("\n");
            if (target > 0 && target < MAX_CPUS) {
#ifdef MALUM_RAMLOG_PA
                g_cpu_reported[target] = 0u;
#endif
                g_cpu_ctx[target] = ctx;
                __asm__ volatile("dmb ishst" ::: "memory");
                g_cpu_entry[target] = entry;
                __asm__ volatile("dsb ishst" ::: "memory");
                /* Wake secondary CPU via firmware/QEMU PSCI SMC into our EL2 trampoline */
                __asm__ volatile("dc civac, %0\ndc civac, %1\ndsb sy"
                                 :: "r"(&g_cpu_ctx[target]), "r"(&g_cpu_entry[target]) : "memory");
#ifdef TARGET_PI5
                el2_flush_xnu_smp_handoff();
                uint64_t psci_mpidr = target << 8; /* BCM2712 Cortex-A76 uses Aff1 = core ID */
#elif defined(MALUM_PSCI_AFF1)
#ifdef MALUM_SMP_FLUSH
                el2_flush_xnu_smp_handoff();
#endif
                uint64_t psci_mpidr = target << 8; /* RK3588: core number in Aff1, Aff0 = 0 */
#else
                uint64_t psci_mpidr = target;
#endif
                uint64_t rc = psci_smc4(0xc4000003ULL, psci_mpidr,
                                        (uint64_t)(uintptr_t)el2_secondary_trampoline, target);
#ifdef MALUM_RAMLOG_PA
                if (rc == 0) {
                    el2_wait_reported(target);
                } else {
                    uart_puts("[EL2 SMP] smc PSCI_CPU_ON rc=");
                    uart_hex(rc);
                    uart_puts("\n");
                }
#else
                uart_puts("[EL2 SMP] smc PSCI_CPU_ON rc="); uart_hex(rc); uart_puts("\n");
#endif
                __asm__ volatile("sev" ::: "memory");
                tf->x[0] = (rc == 0 || rc == (uint64_t)-4LL) ? 0ULL : rc;
            } else {
                tf->x[0] = (uint64_t)-2LL; /* INVALID_PARAMETERS */
            }
        } else if (fid == RAVYN_HVC_BREADCRUMB) {
            uart_puts("[BREADCRUMB] id="); uart_hex(tf->x[1]);
            uart_puts(" a0="); uart_hex(tf->x[2]);
            uart_puts(" a1="); uart_hex(tf->x[3]); uart_puts("\n");
            tf->x[0] = 0ULL;
        } else if (fid == RAVYN_HVC_EL0_TIER1) {
            if (g_t1_logs < 12) {
                g_t1_logs++;
                uart_puts("[EL1-(e) TIER1] pc="); uart_hex(tf->x[1]);
                uart_puts(" insn="); uart_hex(tf->x[2]);
                uart_puts(" page_rewrites="); uart_hex(tf->x[3]); uart_puts("\n");
            }
            tf->x[0] = 0ULL;
        } else if (fid == RAVYN_HVC_EL0_UNHANDLED) {
            if (g_unhandled_el0_logs < 24) {
                g_unhandled_el0_logs++;
                uart_puts("[EL1-(e) UNHANDLED EL0] pc="); uart_hex(tf->x[1]);
                uart_puts(" insn="); uart_hex(tf->x[2]);
                uart_puts(" pa="); uart_hex(tf->x[3]); uart_puts("\n");
            }
            tf->x[0] = 0ULL;
        } else if (fid == 0x77770008ULL) {
#ifdef TARGET_PI5
            const uint32_t intid = (uint32_t)tf->x[1];
            const uint32_t en = (uint32_t)tf->x[2];
            if (intid >= 32u && intid < (SPI_RELAY_WORDS * 32u)) {
                const uint32_t w = intid >> 5;
                const uint32_t bit = 1u << (intid & 31u);
                if (en) {
                    g_spi_relay_mask[w] |= bit;
                    /* Route this SPI to all 4 Cortex-A76 cores (GIC-400 1-N model)
                     * so any idle core in WFI/EL2 delivers it immediately. */
                    volatile uint32_t *gicd = (volatile uint32_t *)GICD_BASE;
                    const uint32_t reg = (0x800u / 4u) + (intid >> 2);
                    const uint32_t shift = (intid & 3u) * 8u;
                    uint32_t cur = gicd[reg];
                    cur = (cur & ~(0xffu << shift)) | (0x0fu << shift);
                    gicd[reg] = cur;
                    __asm__ volatile("dsb sy\nisb" ::: "memory");
                } else {
                    g_spi_relay_mask[w] &= ~bit;
                }
                tf->x[0] = 0ULL;
            } else {
                tf->x[0] = (uint64_t)-2LL;
            }
#else
            tf->x[0] = 0ULL;
#endif
        } else if ((fid & 0xffff0000ULL) == 0xc1000000ULL) {
            tf->x[0] = 0ULL;
        } else if (fid == 0x84000008ULL || fid == 0x84000009ULL) {
            /* PSCI SYSTEM_OFF / SYSTEM_RESET: advertised by PSCI_FEATURES below, so they
             * must actually reach firmware. On success neither call returns. */
            uart_puts(fid == 0x84000008ULL ? "[EL2] PSCI SYSTEM_OFF\n" : "[EL2] PSCI SYSTEM_RESET\n");
            tf->x[0] = psci_smc4(fid, 0ULL, 0ULL, 0ULL);
        } else if (fid == 0x84000000ULL) {
            tf->x[0] = 0x00010001ULL; /* PSCI 1.1 */
        } else if (fid == 0x8400000aULL) {
            tf->x[0] = (tf->x[1] == 0xc4000003ULL || tf->x[1] == 0x84000008ULL ||
                        tf->x[1] == 0x84000009ULL) ? 0ULL : (uint64_t)-1LL;
        } else {
            if (g_hvc_logs < 8) {
                g_hvc_logs++;
                uart_puts("[EL2 HVC/SMC] fid="); uart_hex(fid);
                uart_puts(" @ "); uart_hex(tf->elr); uart_puts("\n");
            }
            tf->x[0] = (uint64_t)-1LL;
        }
        if (ec == 0x17u) tf->elr += 4;
        return;
    }

    uart_puts("\n[EL2 UNEXPECTED SYNC] EC="); uart_hex(ec);
    uart_puts(" ESR="); uart_hex(esr);
    uart_puts(" ELR="); uart_hex(tf->elr);
    uart_puts(" FAR="); uart_hex(far); uart_puts("\n");
    for (;;) __asm__ volatile("wfe");
}

void el2_handle_unhandled(TrapFrame *tf) {
    uint64_t esr = 0, far = 0;
    __asm__ volatile("mrs %0, esr_el2" : "=r"(esr));
    __asm__ volatile("mrs %0, far_el2" : "=r"(far));
    uart_puts("\n[EL2 UNHANDLED] ESR="); uart_hex(esr);
    uart_puts(" ELR="); uart_hex(tf->elr);
    uart_puts(" FAR="); uart_hex(far); uart_puts("\n");
    for (;;) __asm__ volatile("wfe");
}

extern void enter_el1_kernel(uint64_t entry_pa, uint64_t x0_arg);

#ifdef MALUM_EL2_RAMDISK_CHECK
static uint64_t apfs_fletcher64(const volatile uint32_t *blk) {
    uint64_t s1 = 0, s2 = 0;
    for (int i = 2; i < 1024; ++i) {
        s1 = (s1 + blk[i]) % 0xFFFFFFFFULL;
        s2 = (s2 + s1) % 0xFFFFFFFFULL;
    }
    uint64_t c1 = 0xFFFFFFFFULL - ((s1 + s2) % 0xFFFFFFFFULL);
    uint64_t c2 = 0xFFFFFFFFULL - ((s1 + c1) % 0xFFFFFFFFULL);
    return (c2 << 32) | c1;
}

/* Verify the ramdisk's APFS container superblock (Fletcher-64) at the firmware's load address
 * and after stage 1 copied it, and report where the two first differ. */
static void el2_check_ramdisk(void) {
    const volatile uint32_t *src = (const volatile uint32_t *)RAMDISK_STAGE_PA;
    const volatile uint32_t *dst = (const volatile uint32_t *)RAMDISK_PA;
    if (dst[8] != 0x4253584EU) return; /* no "NXSB" at +32: no ramdisk staged */
    uart_puts("[PI5-M27-EL2] Ramdisk NXSB cksum stored=");
    uart_hex(dst[0] | ((uint64_t)dst[1] << 32));
    uart_puts(" staged=");
    uart_hex(apfs_fletcher64(src));
    uart_puts(" copied=");
    uart_hex(apfs_fletcher64(dst));
    uart_puts("\n");
    uint64_t diffs = 0, first = ~0ULL;
    for (uint64_t i = 0; i < 1024; ++i) {
        if (src[i] != dst[i]) {
            if (first == ~0ULL) first = i;
            ++diffs;
        }
    }
    if (first != ~0ULL) {
        uart_puts("[PI5-M27-EL2] Ramdisk copy differs: words=");
        uart_hex(diffs);
        uart_puts(" first@");
        uart_hex(first * 4);
        uart_puts(" staged=");
        uart_hex(src[first]);
        uart_puts(" copied=");
        uart_hex(dst[first]);
        uart_puts("\n");
    }
}
#endif

void el2_secondary_main(uint64_t cpu_id) {
    if (cpu_id >= MAX_CPUS) { for (;;) __asm__ volatile("wfe"); }
    while (g_cpu_entry[cpu_id] == 0) {
        __asm__ volatile("wfe" ::: "memory");
    }
    __asm__ volatile("dmb ish" ::: "memory");
    uint64_t entry = g_cpu_entry[cpu_id];
    uint64_t ctx   = g_cpu_ctx[cpu_id];
    el2_setup_cpu(cpu_id);
    uart_puts("[EL2 SMP] Secondary CPU online -> EL1 cpu="); uart_hex(cpu_id); uart_puts("\n");
#ifdef MALUM_RAMLOG_PA
    g_cpu_reported[cpu_id] = 1u;
    __asm__ volatile("dsb sy\nsev" ::: "memory");
#endif
    enter_el1_kernel(entry, ctx);
}

#ifdef MALUM_EL2_MONITOR_PA
extern void el2_monitor_trampoline(void);

#ifndef MALUM_BOOT_CPU /* with a hand-off, the bootloader's core becomes the monitor */
static void el2_start_monitor(void) {
    g_mon_t0 = el2_cntpct();
    const uint64_t rc =
        psci_smc4(0xc4000003ULL, MALUM_MON_MPIDR, (uint64_t)(uintptr_t)el2_monitor_trampoline, 0ULL);
    uart_puts("[EL2] monitor core mpidr=");
    uart_hex(MALUM_MON_MPIDR);
    uart_puts(" CPU_ON rc=");
    uart_hex(rc);
    uart_puts("\n");
}
#endif
#endif

#ifdef MALUM_BOOT_CPU
/* RK3588 M5: the kernel's boot CPU is not the core the bootloader started (an A55) but MALUM_BOOT_CPU, an
 * A76 whose MPIDR is MALUM_BOOT_CPU << 8. It goes through the secondary path (el2_secondary_trampoline,
 * el2_secondary_main: virtual MPIDR 0x80000000 | MALUM_BOOT_CPU) and enters the kernel's cold-boot entry
 * with boot_args. This core then runs the monitor, if built in, or parks; it prints nothing after a
 * successful CPU_ON, so it never writes the console or RAM log together with the kernel. */
_Static_assert(MALUM_BOOT_CPU > 0 && MALUM_BOOT_CPU < MAX_CPUS, "MALUM_BOOT_CPU indexes the per-CPU arrays");
static void el2_hand_off(void) {
    const uint64_t cpu = MALUM_BOOT_CPU;
    uart_puts("[EL2] kernel boot CPU ");
    uart_hex(cpu);
    uart_puts(" (mpidr ");
    uart_hex(cpu << 8);
    uart_puts("): PSCI CPU_ON\n");
    g_cpu_ctx[cpu] = BOOT_ARGS_PA;
    __asm__ volatile("dmb ishst" ::: "memory");
    g_cpu_entry[cpu] = KERNEL_ENTRY_PA;
    __asm__ volatile("dsb sy\ndc civac, %0\ndc civac, %1\ndsb sy" ::"r"(&g_cpu_ctx[cpu]),
                     "r"(&g_cpu_entry[cpu])
                     : "memory");
    const uint64_t rc =
        psci_smc4(0xc4000003ULL, cpu << 8, (uint64_t)(uintptr_t)el2_secondary_trampoline, cpu);
    __asm__ volatile("sev" ::: "memory");
    if (rc != 0) {
        uart_puts("[EL2] kernel boot CPU: CPU_ON failed, rc=");
        uart_hex(rc);
        uart_puts("\n");
    }
#ifdef MALUM_EL2_MONITOR_PA
    if (rc == 0) {
        g_mon_t0 = el2_cntpct();
        el2_monitor_trampoline(); /* does not return */
    }
#endif
    for (;;)
        __asm__ volatile("wfe");
}
#endif

void el2_main(void) {
    for (int i = 0; i < MAX_CPUS; ++i) {
        g_cpu_entry[i]    = 0ULL;
        g_cpu_ctx[i]      = 0ULL;
        g_relay_hcr[i]    = 0ULL;
        g_relay_active[i] = 0u;
        g_relay_pulses[i] = 0ULL;
#ifdef TARGET_PI5
        g_wfx_traps[i]    = 0ULL;
#endif
    }
    g_sysreg_logs = 0u;
    g_hvc_logs = 0u;
    g_t1_logs = 0u;
    g_unhandled_el0_logs = 0u;

    uart_puts("\n============================================================\n");
    uart_puts("[PI5-M27-EL2] 4-Core SMP Cortex-A76 EL2 Micro-Hypervisor Online!\n");
    uart_puts("[PI5-M27-EL2] Target: Apple macOS 27.2.1 (26B131) vma2\n");

    uint64_t midr = 0, mmfr0 = 0, cntfrq = 0;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(cntfrq));
    uart_puts("[PI5-M27-EL2] MIDR="); uart_hex(midr);
    uart_puts(" MMFR0="); uart_hex(mmfr0);
    uart_puts(" CNTFRQ="); uart_hex(cntfrq); uart_puts("\n");

#ifdef EL2_TRAP_WFI
    g_el2_t0 = el2_cntpct();
#endif
#ifdef MALUM_EL2_HEARTBEAT_S
    g_hb_start = el2_cntpct();
    g_hb_next = g_hb_start + MALUM_EL2_HEARTBEAT_S * el2_cntfrq();
#endif
#ifdef MALUM_WDT_BASE
    {
        g_wdt_deadline = el2_cntpct() + MALUM_WDT_DEADLINE_S * el2_cntfrq();
        el2_wdt_feed();
        uart_puts("[EL2] watchdog kept alive for ");
        uart_hex(MALUM_WDT_DEADLINE_S);
        uart_puts(" s\n");
    }
#endif
    el2_setup_cpu(0);
#ifdef MALUM_EL2_RAMDISK_CHECK
    el2_check_ramdisk();
#endif

#if defined(MALUM_EL2_MONITOR_PA) && !defined(MALUM_BOOT_CPU)
    el2_start_monitor();
#endif
    uart_puts("[PI5-M27-EL2] Entering macOS 27.2.1 (26B131) EL1 @ ");
    uart_hex(KERNEL_ENTRY_PA);
    uart_puts(" boot_args="); uart_hex(BOOT_ARGS_PA); uart_puts("\n");
    uart_puts("============================================================\n");

#ifdef MALUM_BOOT_CPU
    el2_hand_off();
#else
    enter_el1_kernel(KERNEL_ENTRY_PA, BOOT_ARGS_PA);
#endif
}
