/* SPDX-License-Identifier: MIT */
/* arm64 Image for booti: copies u-boot.bin to its link address and starts it, caches off */
_start: b entry
    .long 0
    .quad 0, _end - _start, 0x8, 0, 0, 0
    .ascii "ARM\x64"
    .long 0
entry: msr daifset, #0xf
    adr x1, payload
    ldr x2, =0x800000
    mov x5, x2
    ldr x3, size
1:  ldp x6, x7, [x1], #16
    stp x6, x7, [x2], #16
    subs x3, x3, #16
    b.gt 1b
    dsb sy
    ic iallu
    dsb sy
    isb
    mov x0, #0
    mov x1, #0
    br x5
    .balign 8
size: .quad payload_end - payload
    .ltorg
    .balign 64
payload: .incbin "u-boot.bin"
    .balign 16
payload_end:
_end:
