/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "port.h"

#include <string.h>

/* EHCI's register */
enum {
    P_CONNECTED = 1u << 0,
    P_CONNECT_CHANGE = 1u << 1,
    P_ENABLED = 1u << 2,
    P_ENABLE_CHANGE = 1u << 3,
    P_OVERCURRENT = 1u << 4,
    P_OVERCURRENT_CHANGE = 1u << 5,
    P_RESUME = 1u << 6,
    P_SUSPENDED = 1u << 7,
    P_RESET = 1u << 8,
    P_LINE = 3u << 10,
    P_LINE_LOW = 1u << 10, /* K: a device for 1.5 Mbit/s */
    P_POWER = 1u << 12,
    P_COMPANION = 1u << 13,
};
#define P_CHANGES (P_CONNECT_CHANGE | P_ENABLE_CHANGE | P_OVERCURRENT_CHANGE) /* cleared by writing 1 */

/* OHCI's: what a bit says when read, and does when written */
enum {
    R_CONNECTED = 1u << 0,
    R_DISABLE = 1u << 0,
    R_ENABLED = 1u << 1,
    R_SUSPENDED = 1u << 2,
    R_OVERCURRENT = 1u << 3,
    R_RESUME = 1u << 3,
    R_RESET = 1u << 4,
    R_POWER = 1u << 8,
    R_LOW = 1u << 9,
    R_UNPOWER = 1u << 9,
    R_RESET_CHANGE = 1u << 20,
    R_CHANGES = 0x1fu << 16,
};
enum { ROOT_DESCRIPTOR_A = 18, ROOT_STATUS = 20, ROOT_PORT = 21 };

/* All but the bits that writing clears, and that this write is about */
static void set(struct usb2_port *port, uint32_t clear, uint32_t bits) {
    *port->fast = (*port->fast & ~(P_CHANGES | clear)) | bits;
    (void)*port->fast;
}

static void ms(uint32_t n) {
    hcd_delay_us(n * 1000u);
}

static void to_ehci(struct usb2_port *port) {
    if (!port->at_ohci) return;
    port->at_ohci = false;
    set(port, P_COMPANION, 0);
    ms(5);
}

bool port_start(struct usb2_port *port, volatile uint8_t *ehci, volatile uint8_t *ohci, unsigned index,
                struct hcd_memory *memory) {
    memset(port, 0, sizeof *port);
    /* first the companion, as EHCI takes all ports when it starts */
    if (ohci) {
        if (!ohci_start(&port->ohci, ohci, memory)) return false;
        volatile uint32_t *r = (volatile uint32_t *)ohci;
        r[ROOT_STATUS] = 1u << 16; /* power to all ports, if that is one switch */
        port->slow = r + ROOT_PORT + index;
        *port->slow = R_POWER;
        ms((r[ROOT_DESCRIPTOR_A] >> 24) * 2u);
    }
    if (!ehci_start(&port->ehci, ehci, memory)) return false;
    port->fast = port->ehci.op + 0x11 + index;
    port_power(port, true);
    return true;
}

void port_power(struct usb2_port *port, bool on) {
    if (on) {
        set(port, 0, P_POWER);
        ms(20);
    } else {
        to_ehci(port);
        set(port, P_ENABLED | P_POWER, 0);
    }
    port->powered = on;
    (void)port_look(port);
}

bool port_look(struct usb2_port *port) {
    const struct usb2_port old = *port;
    if (port->at_ohci) {
        const uint32_t s = *port->slow;
        if (s & R_CHANGES & ~(uint32_t)R_RESET_CHANGE)
            *port->slow = s & R_CHANGES & ~(uint32_t)R_RESET_CHANGE;
        port->connected = s & R_CONNECTED;
        port->enabled = s & R_ENABLED;
        port->suspended = s & R_SUSPENDED;
        port->overcurrent = s & R_OVERCURRENT;
        if (port->enabled) port->speed = s & R_LOW ? HCD_LOW : HCD_FULL;
        if (!port->connected) {
            to_ehci(port);
            port->enabled = port->suspended = false;
        }
    } else {
        const uint32_t s = *port->fast;
        if (s & P_CHANGES) set(port, 0, s & P_CHANGES);
        port->connected = s & P_CONNECTED;
        port->enabled = s & P_ENABLED;
        port->suspended = (s & P_SUSPENDED) && !(s & P_RESUME);
        port->overcurrent = s & P_OVERCURRENT;
        if (port->enabled) port->speed = HCD_HIGH;
        /* unplugged and plugged in between two looks */
        if (s & P_CONNECT_CHANGE && port->connected && old.connected) return true;
    }
    return port->connected != old.connected || port->enabled != old.enabled ||
           port->suspended != old.suspended || port->overcurrent != old.overcurrent;
}

static bool reset_at_ohci(struct usb2_port *port) {
    volatile uint32_t *slow = port->slow;
    /* after the switch it takes a while to see the device */
    for (unsigned t = 0; t < 100u && !(*slow & R_CONNECTED); t++)
        ms(2);
    /* The controller's reset has 10 ms, and a root port is to have 50. */
    for (unsigned n = 0; n < 5u; n++) {
        *slow = R_RESET_CHANGE;
        *slow = R_RESET;
        for (unsigned t = 0; t < 50u && !(*slow & R_RESET_CHANGE); t++)
            ms(1);
        if (!(*slow & R_CONNECTED)) break;
    }
    *slow = R_RESET_CHANGE;
    ms(10);
    (void)port_look(port);
    return port->connected && port->enabled;
}

bool port_reset(struct usb2_port *port) {
    if (port->at_ohci) return reset_at_ohci(port);
    const uint32_t s = *port->fast;
    if (!(s & P_CONNECTED)) return false;
    if ((s & P_LINE) != P_LINE_LOW || s & P_ENABLED) {
        set(port, P_ENABLED | P_SUSPENDED, P_RESET);
        ms(50);
        set(port, P_RESET, 0);
        for (unsigned t = 0; t < 20u && *port->fast & P_RESET; t++)
            ms(1);
        ms(10);
        (void)port_look(port);
        if (port->enabled) return true;
        if (!port->connected) return false;
    }
    if (!port->slow) return false;
    set(port, 0, P_COMPANION);
    port->at_ohci = true;
    return reset_at_ohci(port);
}

void port_suspend(struct usb2_port *port) {
    if (port->at_ohci)
        *port->slow = R_SUSPENDED;
    else if (*port->fast & P_ENABLED)
        set(port, 0, P_SUSPENDED);
    ms(4);
    (void)port_look(port);
}

bool port_resume(struct usb2_port *port) {
    if (port->at_ohci) {
        *port->slow = R_RESUME;
        ms(24);
    } else if (*port->fast & P_SUSPENDED) {
        set(port, 0, P_RESUME);
        ms(20);
        set(port, P_RESUME, 0);
        for (unsigned t = 0; t < 10u && *port->fast & P_SUSPENDED; t++)
            ms(1);
    }
    ms(10);
    (void)port_look(port);
    return port->enabled && !port->suspended;
}

void port_disable(struct usb2_port *port) {
    if (port->at_ohci)
        *port->slow = R_DISABLE;
    else
        set(port, P_ENABLED, 0);
    (void)port_look(port);
}
