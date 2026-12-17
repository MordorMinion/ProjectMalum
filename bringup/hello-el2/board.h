/* Board profiles for hello-el2. Select one with -DBOARD_RK3588 or -DBOARD_QEMU. */
#pragma once

#if defined(BOARD_RK3588)
/* UART2: Synopsys DW APB UART (16550), reg-shift 2, 32-bit access. Baud rate left by U-Boot (1,500,000). */
#define BOARD_NAME "rk3588"
#define UART_16550 1
#define UART_BASE 0xfeb50000UL
/* MPIDR of every core except the boot core: A55 cluster Aff1 1..3, A76 cores Aff1 4..7. The boot core
 * (Aff1 0, a Cortex-A55) is skipped at run time by comparing against its own MPIDR. */
#define SECONDARY_MPIDRS {0x000, 0x100, 0x200, 0x300, 0x400, 0x500, 0x600, 0x700}
#define EXPECT_CNTFRQ 24000000UL
#elif defined(BOARD_QEMU)
/* QEMU virt: PL011 at 0x09000000, cores at Aff0 0..3, 62.5 MHz generic timer. */
#define BOARD_NAME "qemu-virt"
#define UART_PL011 1
#define UART_BASE 0x09000000UL
#define SECONDARY_MPIDRS {0x0, 0x1, 0x2, 0x3}
#define EXPECT_CNTFRQ 62500000UL
#else
#error "define BOARD_RK3588 or BOARD_QEMU"
#endif

/* One 4 KiB stack per slot: slot 0 is the boot core, slot i+1 the i-th SECONDARY_MPIDRS entry. */
#define STACK_SLOT_SIZE 0x1000
#define MAX_SLOTS 9
