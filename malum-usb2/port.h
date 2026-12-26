/* A USB 2 port with its two controllers. A device begins at EHCI. If the reset there shows that it is not one for 480 Mbit/s, the
 * port is switched to OHCI until the device is unplugged.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MALUM_USB2_PORT_H
#define MALUM_USB2_PORT_H

#include "hcd.h"

struct usb2_port {
    struct hcd ehci, ohci;
    volatile uint32_t *fast, *slow; /* the port in either's registers */
    bool at_ohci;
    bool powered, connected, enabled, suspended, overcurrent;
    enum hcd_speed speed; /* while enabled */
};

/* `index` of the controllers' port: 0 with the RK3588, where each has one. ohci may be null: then slower devices need a hub. */
bool port_start(struct usb2_port *port, volatile uint8_t *ehci, volatile uint8_t *ohci, unsigned index,
                struct hcd_memory *memory);
void port_power(struct usb2_port *port, bool on);
/* Reads the port's state. True: something has changed */
bool port_look(struct usb2_port *port);
/* These take the time that USB wants, up to 0.4 s. False: there is no device that answers */
bool port_reset(struct usb2_port *port);
bool port_resume(struct usb2_port *port);
void port_suspend(struct usb2_port *port);
void port_disable(struct usb2_port *port);
/* The controller for the port's device */
static inline struct hcd *port_hcd(struct usb2_port *port) {
    return port->at_ohci ? &port->ohci : &port->ehci;
}

#endif
