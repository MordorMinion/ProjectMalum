/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The kernel's part of the RK3588's USB 2 ports (usb2_rk3588.cpp): it hands the controllers and some memory to a program of
 * root, malum-usb2/malum_usb2d.m, which drives them. IOConnectMapMemory64 types: 0 is the memory, 1 + 2 * port a port's EHCI,
 * 2 + 2 * port its OHCI. IOKit takes the cache mode from the caller: kIOMapInhibitCache for registers, kIOMapWriteCombineCache
 * for the memory, which the controllers read without the CPU's caches. */
#ifndef MALUM_USB2_UAPI_H
#define MALUM_USB2_UAPI_H

#include <stdint.h>

#define USB2_SERVICE "MalumUsb2"
#define USB2_PORTS 2u
#define USB2_POOL_BYTES (8u << 20) /* of the area at boot-arg malum_usb2_dma */
#define USB2_REGISTER_BYTES 0x4000u

enum usb2_selector {
    USB2_QUERY, /* out: usb2_info */
    /* in: a port, and the number of its interrupts so far; out: that number, after the next one or half a second. The
     * controller is not allowed to interrupt then (EHCI's USBINTR, OHCI's master enable): that is up to the program again.
     * Unsupported without the lines of the device tree. */
    USB2_WAIT,
};
struct usb2_info {
    uint32_t ports, pool_pa, pool_bytes, pad;
};

#endif
