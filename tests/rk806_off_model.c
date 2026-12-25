/* rk806_off.h against a model of the controller and the chip: prints what the chip was told. argv[1]: the name it gives, in
 * hex; "none": it does not answer. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned id;
static int silent;
static unsigned char regs[256];
static unsigned word, sent[4], taken, enabled, selected, mode;

static unsigned *reg32(unsigned long long pa);
#define RK806_REG32(pa) (*step(pa))
static unsigned *step(unsigned long long pa);
#include "rk806_off.h"

/* Each access is seen after the one before it has been done, so a write is acted upon at the next access. The chip's answer is
 * lost if the controller sends during it: there is one data line. */
static unsigned long long last;
static unsigned *step(unsigned long long pa) {
    if (last == RK3588_SPI2) mode = word >> 18 & 3;
    if (last == RK3588_SPI2 + 0x400 && enabled && selected && mode == 1 && taken < 4)
        sent[taken++] = word & 0xff;
    if (last == RK3588_SPI2 + 0x08) enabled = word;
    if (last == RK3588_SPI2 + 0x0c) {
        if (!word && taken == 4 && sent[0] == 0x80)
            regs[sent[1]] = (unsigned char)sent[3], printf("write %02x = %02x\n", sent[1], sent[3]);
        if (!word) taken = 0;
        selected = word;
    }
    if (last == RK3588_PMU1_IOC + 0x04 || last == RK3588_PMU1_IOC + 0x08) printf("pins %x\n", word);
    last = pa;
    return reg32(pa);
}
static unsigned *reg32(unsigned long long pa) {
    const int answers = enabled && selected && mode == 2 && taken == 3 && sent[0] == 0x00;
    if (pa == RK3588_SPI2 + 0x24) word = silent ? 9 : 4u | (answers ? 0 : 8u);
    if (pa == RK3588_SPI2 + 0x800) word = answers ? regs[sent[1]] : 0;
    return &word;
}
int main(int argc, char **argv) {
    silent = argc > 1 && !strcmp(argv[1], "none");
    id = argc > 1 && !silent ? (unsigned)strtoul(argv[1], NULL, 16) : 0;
    regs[RK806_CHIP_NAME] = (unsigned char)(id >> 8);
    regs[RK806_CHIP_VER] = (unsigned char)id;
    regs[RK806_SYS_CFG3] = 0x20;
    printf("returned %x\n", rk806_power_off());
    return 0;
}
