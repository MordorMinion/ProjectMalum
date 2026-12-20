/* hello-el2 entry: Linux arm64 Image header (for U-Boot booti and QEMU -kernel), boot core and PSCI
 * secondary entry. Runs with the MMU and caches off at the EL it is entered at, position-independent:
 * booti may move the image to any 2 MiB-aligned address. */
#include "board.h"

    .section .text.head, "ax"
    .global _start
_start:
    b       primary_entry           /* code0 */
    .long   0                       /* code1 */
    .quad   0                       /* text_offset */
    .quad   0                       /* image_size incl. .bss (stacks): written by build.py from __bss_end */
    .quad   0x8                     /* flags: little-endian, page size unspecified, any 2 MiB-aligned base */
    .quad   0, 0, 0                 /* res2..res4 */
    .ascii  "ARM\x64"               /* magic */
    .long   0                       /* res5 */

    .text
primary_entry:
    cbnz    x1, go_entry            /* booti and QEMU pass x1 = 0; U-Boot go passes argv */
    mov     x19, x0                 /* FDT pointer from booti / QEMU */
    adr     x1, __bss_start
    adr     x2, __bss_end
1:  cmp     x1, x2
    b.hs    2f
    stp     xzr, xzr, [x1], #16
    b       1b
2:  adr     x1, stacks_end
    mov     sp, x1
    mov     x0, x19
    bl      primary_main
3:  wfe
    b       3b

/* U-Boot `go <image> <fdt>`: x0 = argc, x1 = argv, MMU and caches on. Keeps U-Boot's callee-saved
 * registers and x18 (U-Boot's global data pointer), runs on its own stack and returns go_main's value. */
go_entry:
    stp     x29, x30, [sp, #-112]!
    stp     x18, x19, [sp, #16]
    stp     x20, x21, [sp, #32]
    stp     x22, x23, [sp, #48]
    stp     x24, x25, [sp, #64]
    stp     x26, x27, [sp, #80]
    str     x28, [sp, #96]
    mov     x19, x0
    mov     x20, x1
    mov     x21, sp
    adr     x9, __bss_start
    adr     x10, __bss_end
5:  cmp     x9, x10
    b.hs    6f
    stp     xzr, xzr, [x9], #16
    b       5b
6:  adr     x9, stacks_end
    mov     sp, x9
    mov     x0, x19
    mov     x1, x20
    bl      go_main
    mov     sp, x21
    ldr     x28, [sp, #96]
    ldp     x26, x27, [sp, #80]
    ldp     x24, x25, [sp, #64]
    ldp     x22, x23, [sp, #48]
    ldp     x20, x21, [sp, #32]
    ldp     x18, x19, [sp, #16]
    ldp     x29, x30, [sp], #112
    ret

/* PSCI CPU_ON entry point: x0 = context id = stack slot (1..MAX_SLOTS-1). */
    .global secondary_entry
secondary_entry:
    adr     x1, stacks_end
    sub     x1, x1, x0, lsl #12     /* STACK_SLOT_SIZE = 4 KiB */
    mov     sp, x1
    bl      secondary_main
4:  wfe
    b       4b

    .bss
    .balign 16
stacks:
    .space  STACK_SLOT_SIZE * MAX_SLOTS
stacks_end:
