/* Linked at 0 and run wherever booti places it: build.py rejects any dynamic relocation, so every
 * address the code uses is PC-relative. */
ENTRY(_start)

SECTIONS
{
    . = 0;
    .text : { KEEP(*(.text.head)) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    __load_end = .;
    /* The report buffer sits at a fixed image offset so that a U-Boot script can find it (sdcard.py). */
    ASSERT(__load_end <= 0x10000, "code and data must end below the report buffer at offset 0x10000")
    . = 0x10000;
    __bss_start = .;
    .bss (NOLOAD) : { KEEP(*(.bss.m1report)) *(.bss*) *(COMMON) }
    . = ALIGN(16);
    __bss_end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.interp) *(.dynsym) *(.dynstr) *(.hash) *(.gnu.hash) }
}
