/* In place of hcd.c, ehci.c, ohci.c and port.c: a port with a hub, and at that a disk in memory (480 Mbit/s) and a keyboard
 * (1.5 Mbit/s). malum_usb2d built with this shows Apple's USB stack devices that do not exist, to test all but the hardware.
 * The keyboard presses and releases the shift key once a second. The second port stays empty. SIGUSR1 pulls the hub out and plugs
 * it in again.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../port.h"

enum { STALL = -1, WAIT = -2 };
enum { HUB, DISK, KEYBOARD, NONE };

struct pretended {
    bool there, enabled; /* its port */
    uint8_t address, changes, speed;
    uint8_t setup[8];
    const uint8_t *answer;
    uint32_t left;
    uint8_t scratch[64], next_address;
};
static struct pretended device[NONE] = {{.speed = HCD_HIGH}, {.speed = HCD_HIGH}, {.speed = HCD_LOW}};
static struct hcd_pipe *pipes;
static uint8_t *blocks;
#define BLOCKS 65536u /* 32 MiB */

static volatile sig_atomic_t pulled;
static void pull(int signal) {
    (void)signal;
    pulled = !pulled;
}

static uint32_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static const uint8_t kDevice[NONE][18] = {
    {18, 1, 0, 2, 9, 0, 1, 64, 0x09, 0x12, 1, 0, 0, 1, 0, 1, 0, 1},
    {18, 1, 0, 2, 0, 0, 0, 64, 0x09, 0x12, 2, 0, 0, 1, 1, 2, 3, 1},
    {18, 1, 0x10, 1, 0, 0, 0, 8, 0x09, 0x12, 3, 0, 0, 1, 1, 4, 0, 1},
};
static const uint8_t kHub[] = {9, 2, 25, 0, 1, 1, 0, 0xe0, 0, 9, 4, 0, 0,
                               1, 9, 0,  0, 0, 7, 5, 0x81, 3, 1, 0, 9};
static const uint8_t kDisk[] = {9,    2, 32, 0, 1,    1, 0, 0x80, 50, 9, 4, 0, 0, 2, 8, 6,
                                0x50, 0, 7,  5, 0x81, 2, 0, 2,    0,  7, 5, 2, 2, 0, 2, 0};
static const uint8_t kReport[] = {5,    1, 9,    6, 0xa1, 1,    5,    7, 0x19, 0xe0, 0x29, 0xe7,
                                  0x15, 0, 0x25, 1, 0x75, 1,    0x95, 8, 0x81, 2,    0x95, 1,
                                  0x75, 8, 0x81, 1, 0x95, 6,    0x75, 8, 0x15, 0,    0x25, 0x65,
                                  5,    7, 0x19, 0, 0x29, 0x65, 0x81, 0, 0xc0};
static const uint8_t kKeyboard[] = {9, 2, 34, 0,    1, 1, 0,    0xa0, 50, 9, 4, 0,    0,
                                    1, 3, 1,  1,    0, 9, 0x21, 0x11, 1,  0, 1, 0x22, sizeof kReport,
                                    0, 7, 5,  0x81, 3, 8, 0,    10};
static const struct {
    const uint8_t *data;
    uint8_t size;
} kConfiguration[NONE] = {{kHub, sizeof kHub}, {kDisk, sizeof kDisk}, {kKeyboard, sizeof kKeyboard}};
static const uint8_t kHubDescriptor[] = {9, 0x29, 2, 0xe0, 0, 50, 0, 0, 0xff};

/* 0, or STALL */
static int request(unsigned n) {
    struct pretended *d = &device[n];
    const uint8_t *s = d->setup;
    const unsigned value = s[2] | s[3] << 8, index = s[4] | s[5] << 8;
    static const char *const kText[] = {"", "Malum", "Pretended Disk", "0123456789AB", "Pretended Keyboard"};
    d->answer = d->scratch;
    d->left = 0;
    memset(d->scratch, 0, sizeof d->scratch);
    switch (s[0] << 8 | s[1]) {
    case 0x8006:
    case 0x8106:
        if (s[3] == 1)
            d->answer = kDevice[n], d->left = 18;
        else if (s[3] == 2)
            d->answer = kConfiguration[n].data, d->left = kConfiguration[n].size;
        else if (s[3] == 0x22 && n == KEYBOARD)
            d->answer = kReport, d->left = sizeof kReport;
        else if (s[3] == 3 && s[2] < 5) {
            const char *text = kText[s[2]];
            uint32_t size = 2;
            if (!s[2]) d->scratch[2] = 9, d->scratch[3] = 4, size = 4;
            for (; *text; text++, size += 2)
                d->scratch[size] = (uint8_t)*text;
            d->scratch[0] = (uint8_t)size, d->scratch[1] = 3, d->left = size;
        } else
            return STALL;
        return 0;
    case 0x0005:
        d->next_address = (uint8_t)value;
        return 0;
    case 0x8000:
    case 0x8100:
    case 0x8200:
        d->left = 2;
        return 0;
    case 0x0003: /* may wake the computer */
    case 0x0001:
    case 0x0009:
    case 0x0201:
    case 0x010b:
        return 0;
    case 0xa1fe: /* disk: how many units */
        d->left = 1;
        return n == DISK ? 0 : STALL;
    case 0x210a: /* keyboard: idle, protocol, lamps */
    case 0x210b:
    case 0x2109:
        return n == KEYBOARD ? 0 : STALL;
    case 0xa006:
        d->answer = kHubDescriptor, d->left = sizeof kHubDescriptor;
        return n == HUB ? 0 : STALL;
    case 0xa000:
        d->left = 4;
        return n == HUB ? 0 : STALL;
    case 0xa300: /* a port's state */
        if (n != HUB || !index || index > 2) return STALL;
        d->scratch[0] = 1u | (device[index].enabled ? 2u : 0u);
        d->scratch[1] = 1u | (device[index].speed == HCD_LOW ? 2u : 4u);
        d->scratch[2] = device[index].changes;
        d->left = 4;
        return 0;
    case 0x2303:
        if (n != HUB || !index || index > 2) return STALL;
        if (value == 8 && !device[index].there) device[index].there = true, device[index].changes |= 1;
        if (value == 4)
            device[index].enabled = true, device[index].address = 0, device[index].changes |= 0x10;
        return 0;
    case 0x2301:
        if (n != HUB || !index || index > 2) return STALL;
        if (value >= 16) device[index].changes &= (uint8_t)~(1u << (value - 16));
        if (value == 1) device[index].enabled = false;
        return 0;
    default:
        printf("pretend: device %u does not know request %02x %02x\n", n, s[0], s[1]);
        return STALL;
    }
}

/* The disk: a command, its data, its status */
static struct {
    uint8_t command[31];
    uint32_t left, at;
    uint8_t *data, small[256], failed;
    bool open, sense;
} disk;
static int disk_command(const uint8_t *data, uint32_t size) {
    if (size != 31 || memcmp(data, "USBC", 4)) return STALL;
    memcpy(disk.command, data, 31);
    const uint8_t *c = data + 15;
    const uint32_t wants = data[8] | data[9] << 8 | data[10] << 16 | (uint32_t)data[11] << 24;
    disk.data = disk.small, disk.at = 0, disk.left = 0, disk.failed = 0, disk.open = true;
    memset(disk.small, 0, sizeof disk.small);
    const uint32_t block = (uint32_t)c[2] << 24 | c[3] << 16 | c[4] << 8 | c[5], count = c[7] << 8 | c[8];
    switch (c[0]) {
    case 0x00: /* ready? */
    case 0x1b:
    case 0x1e:
    case 0x35:
        break;
    case 0x03: /* sense: an unknown command */
        disk.small[0] = 0x70, disk.small[2] = 5, disk.small[7] = 10, disk.small[12] = 0x20, disk.left = 18;
        break;
    case 0x12:
        if (c[1]) {
            disk.failed = 1;
            break;
        }
        disk.small[1] = 0x80, disk.small[2] = 4, disk.small[3] = 2, disk.small[4] = 31;
        memcpy(disk.small + 8, "Malum   Pretended Disk  1.0 ", 28);
        disk.left = 36;
        break;
    case 0x1a:
        disk.small[0] = 3, disk.left = 4;
        break;
    case 0x25: {
        const uint32_t last = BLOCKS - 1u;
        disk.small[0] = (uint8_t)(last >> 24), disk.small[1] = (uint8_t)(last >> 16),
        disk.small[2] = (uint8_t)(last >> 8), disk.small[3] = (uint8_t)last, disk.small[6] = 2;
        disk.left = 8;
        break;
    }
    case 0x28:
    case 0x2a:
        if (block + count > BLOCKS)
            disk.failed = 1;
        else
            disk.data = blocks + block * 512u, disk.left = count * 512u;
        break;
    default:
        disk.failed = 1;
    }
    if (disk.left > wants) disk.left = wants;
    return 31;
}
static int disk_in(uint8_t *data, uint32_t size) {
    const uint32_t wants = disk.command[8] | disk.command[9] << 8 | disk.command[10] << 16;
    if (!disk.open) return WAIT;
    if (disk.command[12] && disk.at < wants && (disk.left || disk.failed)) {
        if (disk.failed && disk.at == 0) {
            disk.at = wants;
            return STALL;
        }
        const uint32_t n = size < disk.left ? size : disk.left;
        memcpy(data, disk.data + disk.at, n);
        disk.at += n, disk.left -= n;
        if (!disk.left) disk.at = wants;
        return (int)n;
    }
    uint8_t csw[13] = {'U', 'S', 'B', 'S'};
    memcpy(csw + 4, disk.command + 4, 4);
    csw[12] = disk.failed;
    memcpy(data, csw, size < 13 ? size : 13);
    disk.open = false;
    return 13;
}

/* What the device does with a transfer: how many bytes, STALL or WAIT */
static int act(struct hcd_pipe *p) {
    unsigned n = 0;
    while (n < NONE && !(device[n].enabled && device[n].address == p->config.address))
        n++;
    if (n == NONE) return WAIT;
    struct pretended *d = &device[n];
    if (p->config.speed != d->speed ||
        (n && d->speed != HCD_HIGH && (p->config.hub != device[HUB].address || p->config.hub_port != n))) {
        printf("pretend: device %u is asked at speed %u through hub %u port %u\n", n, p->config.speed,
               p->config.hub, p->config.hub_port);
        return STALL;
    }
    if (p->config.type == HCD_CONTROL) {
        switch (p->stage) {
        case HCD_SETUP:
            memcpy(d->setup, p->data, 8);
            return 8;
        case HCD_IN: {
            if (request(n) == STALL) return STALL;
            const uint32_t asked = d->setup[6] | d->setup[7] << 8,
                           size = d->left < p->length ? d->left : p->length;
            memcpy(p->data, d->answer, size < asked ? size : asked);
            return (int)size;
        }
        case HCD_OUT:
            return (int)p->length;
        default:
            if (!(d->setup[0] & 0x80u) && request(n) == STALL) return STALL;
            if (d->next_address) d->address = d->next_address, d->next_address = 0;
            return 0;
        }
    }
    if (n == HUB) {
        const uint8_t bits = (uint8_t)((device[1].changes ? 2 : 0) | (device[2].changes ? 4 : 0));
        if (!bits) return WAIT;
        p->data[0] = bits;
        return 1;
    }
    if (n == KEYBOARD) {
        static uint32_t next, down;
        if (now_ms() < next) return WAIT;
        next = now_ms() + 1000u;
        memset(p->data, 0, p->length);
        p->data[0] = (down ^= 2u);
        return 8;
    }
    if (p->config.in) return disk_in(p->data, p->length);
    if (disk.open) {
        memcpy(disk.data + disk.at, p->data, p->length);
        disk.at += p->length, disk.left -= p->length < disk.left ? p->length : disk.left;
        return (int)p->length;
    }
    return disk_command(p->data, p->length);
}

struct hcd_pipe *hcd_open(struct hcd *hcd, const struct hcd_config *config) {
    if (config->type == HCD_ISOCHRONOUS || !config->max_packet) return NULL;
    struct hcd_pipe *p = calloc(1, sizeof *p);
    p->hcd = hcd, p->config = *config, p->next = pipes;
    return hcd->pipes = pipes = p;
}
void hcd_close(struct hcd_pipe *pipe) {
    for (struct hcd_pipe **p = &pipes; *p; p = &(*p)->next)
        if (*p == pipe) {
            *p = pipe->next;
            break;
        }
    pipe->hcd->pipes = pipes;
    free(pipe);
}
void hcd_submit(struct hcd_pipe *p, enum hcd_stage stage, void *data, uint32_t length, hcd_done call,
                void *context) {
    p->active = true, p->stage = stage, p->data = data, p->length = length, p->call = call,
    p->context = context;
}
uint32_t hcd_cancel(struct hcd_pipe *p) {
    p->active = false;
    return 0;
}
void hcd_clear(struct hcd_pipe *pipe, bool toggle) {
    (void)pipe, (void)toggle;
}
void hcd_update(struct hcd_pipe *pipe, const struct hcd_config *config) {
    pipe->config.max_packet = config->max_packet;
}
unsigned hcd_poll(struct hcd *hcd) {
    unsigned active = 0;
    for (struct hcd_pipe *p = hcd->pipes, *next; p; p = next) {
        next = p->next;
        if (!p->active) continue;
        active++;
        const int n = act(p);
        if (n == WAIT) continue;
        p->active = false;
        p->call(p->context, n < 0 ? HCD_STALL : HCD_OK, n < 0 ? 0 : (uint32_t)n);
    }
    return active;
}
uint64_t hcd_frame(struct hcd *hcd) {
    (void)hcd;
    return now_ms();
}
bool hcd_memory_init(struct hcd_memory *memory, void *va, uint32_t pa, uint32_t size) {
    (void)memory, (void)va, (void)pa, (void)size;
    return true;
}

bool port_start(struct usb2_port *port, volatile uint8_t *ehci, volatile uint8_t *ohci, unsigned index,
                struct hcd_memory *memory) {
    static bool taken;
    static volatile uint32_t registers[32];
    (void)ehci, (void)ohci, (void)index, (void)memory;
    memset(port, 0, sizeof *port);
    port->ehci.op = registers;
    if (!taken)
        port->fast = registers, blocks = calloc(BLOCKS, 512), device[HUB].there = taken = true,
        signal(SIGUSR1, pull);
    return true;
}
void port_power(struct usb2_port *port, bool on) {
    port->powered = on;
    (void)port_look(port);
}
bool port_look(struct usb2_port *port) {
    const bool was = port->connected;
    port->connected = port->powered && port->fast && !pulled;
    if (!port->connected && port->fast) {
        port->enabled = disk.open = false;
        for (unsigned n = 0; n < NONE; n++)
            device[n].enabled = false, device[n].address = 0, device[n].there = n == HUB,
            device[n].changes = 0;
    }
    return port->connected != was;
}
bool port_reset(struct usb2_port *port) {
    if (!port->connected) return false;
    device[HUB].enabled = port->enabled = true, port->suspended = false, port->speed = HCD_HIGH,
    device[HUB].address = 0;
    return true;
}
bool port_resume(struct usb2_port *port) {
    port->suspended = false;
    return true;
}
void port_suspend(struct usb2_port *port) {
    port->suspended = true;
}
void port_disable(struct usb2_port *port) {
    port->enabled = false;
}
