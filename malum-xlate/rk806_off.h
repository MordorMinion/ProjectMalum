// SPDX-License-Identifier: MIT
/* Switching an RK3588 board off through its power chip, an RK806 on SPI2 (pins "m2", chip select 0: Orange Pi 5 Plus, Rock 5B).
 *
 * TF-A's SYSTEM_OFF only raises GPIO0_A2 and trusts the chip to take that as "off". These boards leave the chip's PWRCTRL1 input
 * without a function, so nothing happens: one core waits for ever, the others and the display go on. Linux sets DEV_OFF in
 * the chip instead (rk8xx-core.c, rk808_power_off(), v6.12), and so does this. Registers: Linux's rk808.h and rk8xx-spi.c for
 * the chip, U-Boot's rk_spi.h for the controller, rk3588-base-pinctrl.dtsi for the pins.
 *
 * Runs at EL2 with the MMU off, when the kernel has stopped. Clocks: SPI2's come up enabled, at 24 to 200 MHz; the divider of
 * 200 keeps the chip's below 1 MHz with each. */
#ifndef MALUM_RK806_OFF_H
#define MALUM_RK806_OFF_H

#include <stdbool.h>
#include <stdint.h>

#ifndef RK806_REG32 /* a test has its own */
#define RK806_REG32(pa) (*(volatile uint32_t *)(uintptr_t)(pa))
#endif

#define RK3588_SPI2 0xfeb20000ULL
#define RK3588_PMU1_IOC 0xfd5f0000ULL

enum { RK806_CHIP_NAME = 0x5a, RK806_CHIP_VER = 0x5b, RK806_SYS_CFG3 = 0x72, RK806_DEV_OFF = 1 };

/* The chip has one data line for both ways, so the controller must not drive it while the chip answers: it sends first and then
 * only receives, with the chip selected all the time. */
static void rk806_start(uint32_t direction) {
    RK806_REG32(RK3588_SPI2 + 0x08) = 0;                  /* ENR: off */
    RK806_REG32(RK3588_SPI2 + 0x00) = 0x2c01 | direction; /* CTRLR0: bytes, mode 0, MSB first, master */
    RK806_REG32(RK3588_SPI2 + 0x04) = 0;                  /* CTRLR1: receive one byte */
    RK806_REG32(RK3588_SPI2 + 0x10) = 200;                /* BAUDR */
    RK806_REG32(RK3588_SPI2 + 0x0c) = 1;                  /* SER: chip select 0 */
    RK806_REG32(RK3588_SPI2 + 0x08) = 1;
}

/* Waits until (SR & mask) == value: bit 0 busy, bit 2 nothing left to send, bit 3 nothing received. */
static bool rk806_status(uint32_t mask, uint32_t value) {
    for (unsigned spins = 0; spins < 1000000u; ++spins)
        if ((RK806_REG32(RK3588_SPI2 + 0x24) & mask) == value) return true;
    return false;
}

/* Command, address low, address high, and the value if it is to be written. */
static bool rk806_send(uint8_t command, uint8_t reg, uint8_t value) {
    rk806_start(1u << 18);
    RK806_REG32(RK3588_SPI2 + 0x400) = command; /* TXDR: the FIFO takes them all */
    RK806_REG32(RK3588_SPI2 + 0x400) = reg;
    RK806_REG32(RK3588_SPI2 + 0x400) = 0;
    if (command & 0x80u) RK806_REG32(RK3588_SPI2 + 0x400) = value;
    return rk806_status(5u, 4u);
}

static void rk806_stop(void) {
    RK806_REG32(RK3588_SPI2 + 0x0c) = 0;
    RK806_REG32(RK3588_SPI2 + 0x08) = 0;
}

/* The register's value, or -1 */
static int rk806_read(uint8_t reg) {
    int value = -1;

    if (rk806_send(0x00, reg, 0)) {
        rk806_start(2u << 18);
        if (rk806_status(8u, 0)) value = (int)(RK806_REG32(RK3588_SPI2 + 0x800) & 0xffu);
    }
    rk806_stop();
    return value;
}

static void rk806_write(uint8_t reg, uint8_t value) {
    (void)rk806_send(0x80, reg, value);
    rk806_stop();
}

/* Returns only if the board is still on: with the chip's name and version, or 0 if the controller did not answer. */
static unsigned rk806_power_off(void) {
    RK806_REG32(RK3588_PMU1_IOC + 0x04) = 0x0ff00110; /* GPIO0_A5 clock, A6 data */
    RK806_REG32(RK3588_PMU1_IOC + 0x08) = 0xf0f01010; /* GPIO0_B1 select, B3 data */
    const int name = rk806_read(RK806_CHIP_NAME), version = rk806_read(RK806_CHIP_VER);
    if (name < 0 || version < 0) return 0;
    const int config = name == 0x80 && version >> 4 == 6 ? rk806_read(RK806_SYS_CFG3) : -1;
    if (config >= 0) rk806_write(RK806_SYS_CFG3, (uint8_t)(config | RK806_DEV_OFF));
    return (unsigned)name << 8 | (unsigned)version;
}

#endif
