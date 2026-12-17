/* Malum RK3588 stage 1 entry: Linux arm64 Image header for U-Boot booti. Runs with the MMU and caches off
 * at EL2, position-independent: booti may place the image at any 2 MiB-aligned address. */
    .section .text.head, "ax"
    .global _start
_start:
    b       entry                   /* code0 */
    .long   0                       /* code1 */
    .quad   0                       /* text_offset */
    .quad   0                       /* image_size: written by pack_rk3588.py (payloads included) */
    .quad   0x8                     /* flags: little-endian, page size unspecified, any 2 MiB-aligned base */
    .quad   0, 0, 0                 /* res2..res4 */
    .ascii  "ARM\x64"               /* magic */
    .long   0                       /* res5 */

    .text
entry:
    msr     daifset, #0xf
    adr     x1, stack_end
    mov     sp, x1
    adr     x0, _start
    bl      stage1_main             /* does not return */
1:  wfe
    b       1b

    .bss
    .balign 16
    .space  0x2000
stack_end:
