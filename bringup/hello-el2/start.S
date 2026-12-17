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
