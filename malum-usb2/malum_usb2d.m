/* malum_usb2d: the RK3588's USB 2 ports for macOS. Its kernel has no driver for EHCI and OHCI, but an interface for controllers
 * whose driver is a program (IOUSBHostControllerInterface), on which all of Apple's USB stack works. This program is that driver:
 * each port is a controller of its own, with a serial queue on which all of it happens. The hardware is in port.c, ehci.c and
 * ohci.c; the kernel lends it to this program (malum-kext/usb2_uapi.h).
 *
 * The kernel wakes a thread for each port when a controller interrupts. Without that, the program looks at them: each 0.1 ms
 * while data moves, twice in the interval of an input device while it only waits for those, and ten times a second for a device at
 * an empty port.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOUSBHost/IOUSBHost.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <unistd.h>

#include "port.h"
#include "usb2_uapi.h"

static bool verbose;
#define LOG(...)                                                                                             \
    (printf("%.4f ", (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9), printf(__VA_ARGS__),            \
     putchar('\n'))
#define TALK(...) (verbose ? (void)LOG(__VA_ARGS__) : (void)0)

void hcd_delay_us(uint32_t us) {
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    mach_wait_until(mach_absolute_time() + (uint64_t)us * 1000u * base.denom / base.numer);
}

@class Bus;

@interface Device : NSObject {
  @public
    IOUSBHostCIDeviceStateMachine *state;
    uint32_t route;
    enum hcd_speed speed;
    uint8_t hub, hubPort;     /* the transaction translator that it is behind */
    enum hcd_speed below[16]; /* the speeds of the devices at its ports, if it is a hub */
    NSMutableDictionary<NSNumber *, id> *endpoints;
}
@end
@implementation Device
@end

@interface Endpoint : NSObject {
  @public
    IOUSBHostCIEndpointStateMachine *state;
    __unsafe_unretained Bus *bus;
    __unsafe_unretained Device *device;
    struct hcd_pipe *pipe;
    const IOUSBHostCIMessage *current; /* what is on the way */
    uint8_t setup[8];
    /* Isochronous: the next message that is not queued yet, the time of the last one that is, in frames or eighths, and how the
     * controller's frames are numbered for macOS, which knows those of EHCI only. */
    const IOUSBHostCIMessage *ahead;
    uint64_t last;
    int64_t shift;
}
- (void)pump;
- (void)finished:(enum hcd_status)status length:(uint32_t)length;
@end

@interface Bus : NSObject {
  @public
    unsigned number;
    struct usb2_port port;
    struct hcd_memory memory;
    IOUSBHostControllerInterface *interface;
    dispatch_queue_t queue;
    dispatch_source_t timer;
    uint64_t lookAt;
    unsigned looks;
    bool interrupts;      /* they come */
    unsigned unannounced; /* in a row: events without one */
    NSMutableDictionary<NSNumber *, Device *> *devices;
    NSMutableArray<Endpoint *> *timed; /* the isochronous ones */
}
- (void)soon;
@end

/* ---- transfers ---- */

static void finished(void *context, enum hcd_status status, uint32_t length) {
    [(__bridge Endpoint *)context finished:status length:length];
}

@implementation Endpoint

/* The oldest message that is not done. A queue is a ring, whose last message leads to the first: that is done by being looked at.
 * nil: there is none, or the endpoint is to rest. */
- (const IOUSBHostCIMessage *)oldest {
    for (int links = 0; links < 4; links++) {
        const IOUSBHostCIMessage *m = state.currentTransferMessage;
        if (state.endpointState != IOUSBHostCIEndpointStateActive || !m ||
            !(m->control & IOUSBHostCIMessageControlValid))
            return NULL;
        if ((m->control & IOUSBHostCIMessageControlType) != IOUSBHostCIMessageTypeLink) return m;
        NSError *e = nil; /* no answer is wanted, so that it says it has sent none */
        [state enqueueTransferCompletionForMessage:m
                                            status:IOUSBHostCIMessageStatusSuccess
                                    transferLength:0
                                             error:&e];
        if (state.currentTransferMessage == m) {
            LOG("port %u: stands at a link: %s", bus->number, e.localizedDescription.UTF8String);
            return NULL;
        }
    }
    return NULL;
}

/* The present frame, as macOS counts them */
- (uint64_t)frame {
    return hcd_frame(pipe->hcd) + (uint64_t)shift;
}

/* Queue what has come for an isochronous pipe. macOS says for which frame each message is, by its last eight bits; at high speed
 * there are several in a frame then, one after the other. The messages are looked at ahead of the state machine, which only
 * knows the oldest. */
- (void)pumpPackets {
    if (state.endpointState != IOUSBHostCIEndpointStateActive) return;
    if (!ahead) ahead = [self oldest];
    const bool high = pipe->config.speed == HCD_HIGH;
    const uint32_t step = hcd_packet_interval(pipe), parts = high ? 8 : 1;
    while (ahead && ahead->control & IOUSBHostCIMessageControlValid) {
        const uint32_t type = ahead->control & IOUSBHostCIMessageControlType;
        if (type == IOUSBHostCIMessageTypeLink) {
            ahead = (const IOUSBHostCIMessage *)(uintptr_t)ahead->data1;
            continue;
        }
        if (type != IOUSBHostCIMessageTypeIsochronousTransfer) {
            LOG("port %u: transfer of type %u at an isochronous endpoint", bus->number, type);
            return;
        }
        const uint64_t now = [self frame];
        uint64_t when = last + step;
        if (ahead->control & IOUSBHostCIIsochronousTransferControlASAP) {
            if (when / parts < now + 2) when = (now + 2) * parts;
        } else {
            const uint8_t wanted =
                (uint8_t)((ahead->control & IOUSBHostCIIsochronousTransferControlFrameNumber) >>
                          IOUSBHostCIIsochronousTransferControlFrameNumberPhase);
            const uint64_t frame = now + (uint64_t)(int64_t)(int8_t)(uint8_t)(wanted - (uint8_t)now);
            if (when / parts != frame) when = frame * parts;
        }
        if (!hcd_packet(pipe, when / parts - (uint64_t)shift, (uint8_t)(when % parts),
                        (void *)(uintptr_t)ahead->data1,
                        ahead->data0 & IOUSBHostCIIsochronousTransferData0Length, finished,
                        (__bridge void *)self))
            return; /* later: [Bus look] comes by again */
        last = when;
        ahead++;
    }
}

/* Start the next transfer, if there is one and nothing is on its way. */
- (void)pump {
    if (pipe && pipe->config.type == HCD_ISOCHRONOUS) {
        const bool idle = !pipe->active;
        [self pumpPackets];
        if (idle && pipe->active) [bus soon];
        return;
    }
    if (current || !pipe) return;
    const IOUSBHostCIMessage *m = [self oldest];
    if (!m) return;
    const uint32_t type = m->control & IOUSBHostCIMessageControlType;
    const uint32_t length = m->data0 & IOUSBHostCINormalTransferData0Length;
    void *data = (void *)(uintptr_t)m->data1;
    const bool asks = setup[0] & 0x80u,
               more = setup[6] | setup[7]; /* the direction, and whether there is data */
    enum hcd_stage stage;
    current = m;
    if (pipe->config.type == HCD_CONTROL)
        TALK("port %u: device %lu transfer at %p: %08x %08x %016llx, state %ld", bus->number,
             state.deviceAddress, (void *)m, m->control, m->data0, m->data1, (long)state.endpointState);
    switch (type) {
    case IOUSBHostCIMessageTypeSetupTransfer:
        memcpy(setup, &m->data1, 8);
        hcd_submit(pipe, HCD_SETUP, setup, 8, finished, (__bridge void *)self);
        break;
    case IOUSBHostCIMessageTypeNormalTransfer:
        stage = pipe->config.type == HCD_CONTROL ? (asks ? HCD_IN : HCD_OUT)
                : pipe->config.in                ? HCD_IN
                                                 : HCD_OUT;
        hcd_submit(pipe, stage, data, length, finished, (__bridge void *)self);
        break;
    case IOUSBHostCIMessageTypeStatusTransfer:
        hcd_submit(pipe, asks && more ? HCD_STATUS_OUT : HCD_STATUS_IN, NULL, 0, finished,
                   (__bridge void *)self);
        break;
    default: {
        NSError *e = nil;
        LOG("port %u: transfer of type %u at endpoint 0x%x", bus->number, type, pipe->config.endpoint);
        current = NULL;
        [state enqueueTransferCompletionForMessage:m
                                            status:IOUSBHostCIMessageStatusError
                                    transferLength:0
                                             error:&e];
        return;
    }
    }
    [bus soon];
}

- (void)finished:(enum hcd_status)status length:(uint32_t)length {
    const IOUSBHostCIMessage *m = pipe->config.type == HCD_ISOCHRONOUS ? [self oldest] : current;
    if (!m) return; /* it was told to rest meanwhile */
    const uint32_t type = m->control & IOUSBHostCIMessageControlType;
    /* The speed of a device behind a hub is only in the hub's answer about the port: nobody else tells this program. */
    if (status == HCD_OK && type == IOUSBHostCIMessageTypeNormalTransfer && length >= 4 && setup[0] == 0xa3 &&
        setup[1] == 0 && setup[4] && setup[4] < 16 && pipe->config.type == HCD_CONTROL) {
        const uint8_t *s = (const uint8_t *)(uintptr_t)m->data1;
        device->below[setup[4]] = s[1] & 2u ? HCD_LOW : s[1] & 4u ? HCD_HIGH : HCD_FULL;
    }
    static const IOUSBHostCIMessageStatus as[] = {
        [HCD_OK] = IOUSBHostCIMessageStatusSuccess,
        [HCD_STALL] = IOUSBHostCIMessageStatusStallError,
        [HCD_ERROR] = IOUSBHostCIMessageStatusTransactionError,
        [HCD_BABBLE] = IOUSBHostCIMessageStatusOverrunError,
        [HCD_MISSED] = IOUSBHostCIMessageStatusMissedServiceError,
    };
    if (status != HCD_OK)
        TALK("port %u: device %lu endpoint 0x%lx: %s after %u bytes", bus->number, state.deviceAddress,
             state.endpointAddress,
             status == HCD_STALL   ? "stall"
             : status == HCD_ERROR ? "error"
                                   : "babble",
             length);
    if (pipe->config.type == HCD_CONTROL) TALK("port %u: ... %d, %u bytes", bus->number, status, length);
    NSError *e = nil;
    current = NULL;
    if (![state enqueueTransferCompletionForMessage:m
                                             status:as[status]
                                     transferLength:type == IOUSBHostCIMessageTypeSetupTransfer
                                                        ? 0
                                                        : length /* only data counts */
                                              error:&e])
        LOG("port %u: completion refused: %s", bus->number, e.localizedDescription.UTF8String);
    [self pump];
}

/* Nothing is on its way afterwards. `tell`: the kernel wants to know how far the last one came. */
- (void)quiet:(BOOL)tell {
    const IOUSBHostCIMessage *m = current;
    if (pipe &&
        pipe->config.type == HCD_ISOCHRONOUS) { /* what was not over goes again, for its time or as missed */
        (void)hcd_cancel(pipe);
        ahead = NULL;
        return;
    }
    if (!m) return;
    const uint32_t length = hcd_cancel(pipe);
    current = NULL;
    NSError *e = nil;
    /* If nothing of it was done, it stays the next transfer: the kernel pauses an endpoint now and then and goes on. */
    if (tell && length &&
        ![state enqueueTransferCompletionForMessage:m
                                             status:IOUSBHostCIMessageStatusEndpointStopped
                                     transferLength:length
                                              error:&e])
        LOG("port %u: completion refused: %s", bus->number, e.localizedDescription.UTF8String);
}

- (void)remove {
    [self quiet:NO];
    [bus->timed removeObject:self];
    hcd_close(pipe);
    pipe = NULL;
}
@end

/* ---- devices and the port ---- */

static uint32_t commandType(const IOUSBHostCIMessage *m) {
    return m->control & IOUSBHostCIMessageControlType;
}

@implementation Bus

- (void)refuse:(const IOUSBHostCIMessage *)m status:(IOUSBHostCIMessageStatus)status {
    IOUSBHostCIMessage answer = *m;
    answer.control = (m->control & ~(uint32_t)IOUSBHostCIMessageControlStatus) |
                     (uint32_t)status << IOUSBHostCIMessageControlStatusPhase |
                     IOUSBHostCIMessageControlValid;
    NSError *e = nil;
    LOG("port %u: refused %s", number, [interface descriptionForMessage:m].UTF8String);
    [interface enqueueInterrupt:&answer expedite:YES error:&e];
}

- (void)controllerCommand:(const IOUSBHostCIMessage *)m {
    IOUSBHostCIControllerStateMachine *s = interface.controllerStateMachine;
    NSError *e = nil;
    if (![s inspectCommand:m error:&e]) {
        [self refuse:m status:IOUSBHostCIMessageStatusNotPermitted];
        return;
    }
    if (commandType(m) == IOUSBHostCIMessageTypeControllerFrameNumber) {
        uint64_t frame, stamp;
        [self frame:&frame at:&stamp];
        [s respondToCommand:m status:IOUSBHostCIMessageStatusSuccess frame:frame timestamp:stamp error:&e];
        return;
    }
    [s respondToCommand:m status:IOUSBHostCIMessageStatusSuccess error:&e];
    if (commandType(m) == IOUSBHostCIMessageTypeControllerStart) [self tellFrame];
}

/* A frame's number and when it began. macOS works out from two of these how long a frame is, and gives the controller up when that
 * is off by more than 1 %. So it is measured where the count changes, within some microseconds. */
- (void)frame:(uint64_t *)frame at:(uint64_t *)stamp {
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    const uint64_t eighth = 125000u * (uint64_t)base.denom / base.numer;
    uint64_t count = 0, now = 0, before;
    for (int attempt = 0; attempt < 20; attempt++) {
        const uint64_t first = hcd_eighth(&port.ehci), begin = mach_absolute_time();
        do {
            before = mach_absolute_time();
            count = hcd_eighth(&port.ehci);
            now = mach_absolute_time();
        } while (count == first && now - begin < 4 * eighth);
        if (now - before < eighth / 20 && count == first + 1) break; /* else something came between */
    }
    *frame = count / 8;
    *stamp = now - count % 8 * eighth;
}

/* The sound driver asks for the time of the frames before it has queued anything, and macOS then only knows what it was told. */
- (void)tellFrame {
    IOUSBHostCIControllerStateMachine *s = interface.controllerStateMachine;
    if (s.controllerState != IOUSBHostCIControllerStateActive) return;
    uint64_t frame, stamp;
    NSError *e = nil;
    [self frame:&frame at:&stamp];
    if (![s enqueueUpdatedFrame:frame timestamp:stamp error:&e])
        LOG("port %u: frame refused: %s", number, e.localizedDescription.UTF8String);
}

static IOUSBHostCIDeviceSpeed speedOf(enum hcd_speed speed) {
    return speed == HCD_HIGH  ? IOUSBHostCIDeviceSpeedHigh
           : speed == HCD_LOW ? IOUSBHostCIDeviceSpeedLow
                              : IOUSBHostCIDeviceSpeedFull;
}

/* What the port's registers say, for the kernel. `expected`: the change is the answer to a command. */
- (void)tell:(IOUSBHostCIPortStateMachine *)s expected:(BOOL)expected {
    NSError *e = nil;
    if (!s.powered) return;
    if (s.connected != port.connected) s.connected = port.connected;
    if (s.overcurrent != port.overcurrent) s.overcurrent = port.overcurrent;
    const IOUSBHostCILinkState link = !port.connected  ? IOUSBHostCILinkStateRxDetect
                                      : port.suspended ? IOUSBHostCILinkStateU3
                                      : port.enabled   ? IOUSBHostCILinkStateU0
                                                       : IOUSBHostCILinkStatePolling;
    const IOUSBHostCIDeviceSpeed speed =
        port.connected && port.enabled ? speedOf(port.speed) : IOUSBHostCIDeviceSpeedNone;
    if (s.linkState != link || s.speed != speed)
        [s updateLinkState:link speed:speed inhibitLinkStateChange:expected error:&e];
}

- (void)portCommand:(const IOUSBHostCIMessage *)m {
    NSError *e = nil;
    IOUSBHostCIPortStateMachine *s = [interface getPortStateMachineForCommand:m error:&e];
    if (!s || ![s inspectCommand:m error:&e]) {
        [self refuse:m status:IOUSBHostCIMessageStatusNotPermitted];
        return;
    }
    IOUSBHostCIMessageStatus status = IOUSBHostCIMessageStatusSuccess;
    switch (commandType(m)) {
    case IOUSBHostCIMessageTypePortPowerOn:
        port_power(&port, true);
        s.powered = YES;
        break;
    case IOUSBHostCIMessageTypePortPowerOff:
        port_power(&port, false);
        s.powered = NO;
        break;
    case IOUSBHostCIMessageTypePortReset: {
        const bool ok = port_reset(&port);
        LOG("port %u: reset, %s", number,
            !ok                      ? "no device answers"
            : port.speed == HCD_HIGH ? "480 Mbit/s"
            : port.speed == HCD_LOW  ? "1.5 Mbit/s"
                                     : "12 Mbit/s");
        break;
    }
    case IOUSBHostCIMessageTypePortSuspend:
        port_suspend(&port);
        break;
    case IOUSBHostCIMessageTypePortResume:
        (void)port_resume(&port);
        break;
    case IOUSBHostCIMessageTypePortDisable:
        port_disable(&port);
        break;
    default:
        (void)port_look(&port);
        break;
    }
    [self tell:s expected:YES];
    [s respondToCommand:m status:status error:&e];
}

struct outcome {
    bool called;
    enum hcd_status status;
};
static void answered(void *context, enum hcd_status status, uint32_t length) {
    *(struct outcome *)context = (struct outcome){true, status};
    (void)length;
}
static void interest(void *context, io_service_t service, uint32_t type, void *argument) {
    LOG("the kernel's controller: message 0x%x, %p", type, argument);
}

/* The first request to a device, which has address 0 after a reset: its address. The program chooses it. */
- (BOOL)give:(uint8_t)address to:(Device *)d {
    const struct hcd_config c = {.type = HCD_CONTROL,
                                 .speed = (uint8_t)d->speed,
                                 .max_packet = d->speed == HCD_HIGH ? 64 : 8,
                                 .hub = d->hub,
                                 .hub_port = d->hubPort};
    struct hcd_pipe *pipe = hcd_open(port_hcd(&port), &c);
    if (!pipe) return NO;
    struct outcome r;
    uint8_t request[8] = {0, 5, address};
    BOOL ok = NO;
    /* a device that has just been reset may need a second try */
    for (int attempt = 0; attempt < 3 && !ok; attempt++) {
        ok = YES;
        for (int stage = 0; stage < 2 && ok; stage++) {
            r.called = false;
            hcd_submit(pipe, stage ? HCD_STATUS_IN : HCD_SETUP, stage ? NULL : request, stage ? 0 : 8,
                       answered, &r);
            for (int t = 0; t < 2500 && !r.called; t++) {
                (void)hcd_poll(pipe->hcd);
                if (!r.called) hcd_delay_us(200);
            }
            if (!r.called) (void)hcd_cancel(pipe);
            ok = r.called && r.status == HCD_OK;
        }
        if (!ok) hcd_clear(pipe, true), hcd_delay_us(20000);
    }
    hcd_close(pipe);
    hcd_delay_us(5000); /* it has 2 ms for the change */
    return ok;
}

- (void)createDevice:(const IOUSBHostCIMessage *)m {
    NSError *e = nil;
    IOUSBHostCIDeviceStateMachine *s =
        [[IOUSBHostCIDeviceStateMachine alloc] initWithInterface:interface command:m error:&e];
    if (!s) {
        [self refuse:m status:IOUSBHostCIMessageStatusBadArgument];
        return;
    }
    Device *d = [Device new];
    d->state = s;
    d->endpoints = [NSMutableDictionary new];
    d->route = (m->data0 & IOUSBHostCIDeviceCreateCommandData0Route) >>
               IOUSBHostCIDeviceCreateCommandData0RoutePhase;
    d->speed = port.speed;
    /* A route has four bits for the hub's port at each tier, the nearest to the root lowest. */
    if (d->route) {
        unsigned tier = 0;
        while (tier < 4 && d->route >> 4 * (tier + 1))
            tier++;
        const uint32_t upRoute = d->route & ((1u << 4 * tier) - 1u), at = d->route >> 4 * tier & 15u;
        Device *up = nil;
        for (NSNumber *k in devices)
            if (devices[k]->route == upRoute) up = devices[k];
        if (!up) {
            [s respondToCommand:m status:IOUSBHostCIMessageStatusBadArgument error:&e];
            return;
        }
        d->speed = up->speed == HCD_HIGH ? up->below[at] : up->below[at] == HCD_LOW ? HCD_LOW : HCD_FULL;
        if (d->speed != HCD_HIGH) {
            const bool translator = up->speed == HCD_HIGH;
            d->hub = translator ? (uint8_t)up->state.deviceAddress : up->hub;
            d->hubPort = translator ? (uint8_t)at : up->hubPort;
        }
    }
    uint8_t address = 1;
    while (address < 127 && devices[@(address)])
        address++;
    const BOOL ok = [self give:address to:d];
    LOG("port %u: device %u, route 0x%x, speed %s%s", number, address, d->route,
        d->speed == HCD_HIGH  ? "480"
        : d->speed == HCD_LOW ? "1.5"
                              : "12",
        ok ? "" : ": no answer");
    if (ok) devices[@(address)] = d;
    [s respondToCommand:m
                 status:ok ? IOUSBHostCIMessageStatusSuccess : IOUSBHostCIMessageStatusTransactionError
          deviceAddress:address
                  error:&e];
}

- (void)deviceCommand:(const IOUSBHostCIMessage *)m {
    NSError *e = nil;
    if (commandType(m) == IOUSBHostCIMessageTypeDeviceCreate) {
        [self createDevice:m];
        return;
    }
    NSNumber *address = @(m->data0 & IOUSBHostCICommandMessageData0DeviceAddress);
    Device *d = devices[address];
    if (!d || ![d->state inspectCommand:m error:&e]) {
        [self refuse:m status:IOUSBHostCIMessageStatusNotPermitted];
        return;
    }
    if (commandType(m) == IOUSBHostCIMessageTypeDeviceDestroy) {
        for (Endpoint *p in d->endpoints.allValues)
            [p remove];
        [d->endpoints removeAllObjects];
        [devices removeObjectForKey:address];
    }
    [d->state respondToCommand:m status:IOUSBHostCIMessageStatusSuccess error:&e];
}

/* The endpoint's descriptor, alone or in a configuration made for the purpose */
static const uint8_t *endpointDescriptor(uint64_t at) {
    const uint8_t *d = (const uint8_t *)(uintptr_t)at;
    if (!d) return NULL;
    if (d[1] == 5) return d;
    if (d[1] != 2) return NULL;
    const uint8_t *end = d + (d[2] | d[3] << 8);
    for (; d + 7 <= end && d[0]; d += d[0])
        if (d[1] == 5) return d;
    return NULL;
}

static struct hcd_config configOf(Device *d, uint8_t endpoint, const uint8_t *descriptor) {
    const uint16_t packet = (uint16_t)(descriptor[4] | descriptor[5] << 8);
    return (struct hcd_config){.address = (uint8_t)d->state.deviceAddress,
                               .endpoint = endpoint & 15u,
                               .in = endpoint >> 7,
                               .type = endpoint & 15u ? descriptor[3] & 3u : HCD_CONTROL,
                               .speed = (uint8_t)d->speed,
                               .max_packet = packet & 0x7ffu,
                               .mult = (uint8_t)(1u + (d->speed == HCD_HIGH ? packet >> 11 & 3u : 0u)),
                               .interval = descriptor[6],
                               .hub = d->hub,
                               .hub_port = d->hubPort};
}

- (void)endpointCommand:(const IOUSBHostCIMessage *)m {
    NSError *e = nil;
    Device *d = devices[@(m->data0 & IOUSBHostCICommandMessageData0DeviceAddress)];
    const uint8_t endpoint = (uint8_t)((m->data0 & IOUSBHostCICommandMessageData0EndpointAddress) >>
                                       IOUSBHostCICommandMessageData0EndpointAddressPhase);
    if (commandType(m) == IOUSBHostCIMessageTypeEndpointCreate) {
        IOUSBHostCIEndpointStateMachine *s =
            d ? [[IOUSBHostCIEndpointStateMachine alloc] initWithInterface:interface command:m error:&e]
              : nil;
        const uint8_t *descriptor = endpointDescriptor(m->data1);
        if (!s || !descriptor) {
            [self refuse:m status:IOUSBHostCIMessageStatusBadArgument];
            return;
        }
        const struct hcd_config c = configOf(d, endpoint, descriptor);
        Endpoint *p = [Endpoint new];
        p->state = s;
        p->bus = self;
        p->device = d;
        p->pipe = hcd_open(port_hcd(&port), &c);
        TALK("port %u: device %u endpoint 0x%02x: type %u, %u bytes, interval %u%s", number, c.address,
             endpoint, c.type, c.max_packet, c.interval, p->pipe ? "" : ": not supported");
        if (p->pipe) {
            d->endpoints[@(endpoint)] = p;
            p->shift = (int64_t)(hcd_frame(&port.ehci) - hcd_frame(p->pipe->hcd));
            if (c.type == HCD_ISOCHRONOUS) [timed addObject:p];
        }
        [s respondToCommand:m
                     status:p->pipe ? IOUSBHostCIMessageStatusSuccess : IOUSBHostCIMessageStatusNoResources
                      error:&e];
        return;
    }
    Endpoint *p = d ? d->endpoints[@(endpoint)] : nil;
    if (!p || ![p->state inspectCommand:m error:&e]) {
        [self refuse:m status:IOUSBHostCIMessageStatusNotPermitted];
        return;
    }
    switch (commandType(m)) {
    case IOUSBHostCIMessageTypeEndpointDestroy:
        [p remove];
        [d->endpoints removeObjectForKey:@(endpoint)];
        break;
    case IOUSBHostCIMessageTypeEndpointPause:
        [p quiet:YES];
        break;
    case IOUSBHostCIMessageTypeEndpointUpdate: {
        const uint8_t *descriptor = endpointDescriptor(m->data1);
        if (descriptor) {
            const struct hcd_config c = configOf(d, endpoint, descriptor);
            hcd_update(p->pipe, &c);
        }
        break;
    }
    case IOUSBHostCIMessageTypeEndpointReset:
        [p quiet:NO];
        hcd_clear(p->pipe, m->data1 & IOUSBHostCIEndpointResetCommandData1ClearState);
        break;
    default: /* the next transfer is somewhere else: its state machine sees to that */
        p->ahead = NULL;
        break;
    }
    [p->state respondToCommand:m status:IOUSBHostCIMessageStatusSuccess error:&e];
}

- (void)command:(IOUSBHostCIMessage)m {
    const uint32_t type = commandType(&m);
    TALK("port %u: %s", number, [interface descriptionForMessage:&m].UTF8String);
    if (type < IOUSBHostCIMessageTypePortPowerOn)
        [self controllerCommand:&m];
    else if (type < IOUSBHostCIMessageTypeDeviceCreate)
        [self portCommand:&m];
    else if (type < IOUSBHostCIMessageTypeEndpointCreate)
        [self deviceCommand:&m];
    else
        [self endpointCommand:&m];
}

- (void)doorbell:(IOUSBHostCIDoorbell)bell {
    NSError *e = nil;
    Device *d = devices[@(bell & IOUSBHostCIDoorbellDeviceAddress)];
    Endpoint *p = d ? d->endpoints[@((bell & IOUSBHostCIDoorbellEndpointAddress) >>
                                     IOUSBHostCIDoorbellEndpointAddressPhase)]
                    : nil;
    if (p && [p->state processDoorbell:bell error:&e]) [p pump];
}

/* ---- looking after it ---- */

- (void)after:(uint64_t)ns {
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)ns), DISPATCH_TIME_FOREVER, 0);
}
- (void)soon {
    [self after:50 * NSEC_PER_USEC];
}

/* On the queue, after an interrupt of one of them; both are silent until they are allowed again. */
- (void)interrupted {
    const unsigned what = hcd_events(&port.ehci) | hcd_events(&port.ohci);
    unannounced = 0;
    if (what & HCD_PORT) lookAt = 0;
    if (what & HCD_BROKEN) LOG("port %u: the controller reports an error of the host", number);
    [self look];
    if (interrupts) hcd_interrupts(&port.ehci, true), hcd_interrupts(&port.ohci, true);
}
/* Waits for the next interrupt after `*seen` of them, half a second at most. False: there never are any. */
- (BOOL)wait:(io_connect_t)connection seen:(uint64_t *)seen {
    const uint64_t in[] = {number - 1, *seen};
    uint32_t n = 1;
    return IOConnectCallScalarMethod(connection, USB2_WAIT, in, 2, seen, &n) == KERN_SUCCESS;
}
/* Both controllers have to show that their interrupts arrive, or the program goes on looking by itself. Before there are any
 * transfers, so not on the queue. */
- (void)listen:(io_connect_t)connection {
    uint64_t seen = 0;
    BOOL ok = YES;
    for (int i = 0; ok && i < 2; i++) {
        struct hcd *hcd = i ? &port.ohci : &port.ehci;
        ok = [self wait:connection seen:&seen]; /* what there was before */
        const uint64_t before = seen;
        hcd_interrupt_test(hcd, true);
        ok = ok && [self wait:connection seen:&seen] && seen != before;
        hcd_interrupt_test(hcd, false);
        if (!ok) LOG("port %u: no interrupts from %s, looking instead", number, i ? "OHCI" : "EHCI");
    }
    if (!ok) return;
    interrupts = true;
    __unsafe_unretained Bus *me = self;
    [NSThread detachNewThreadWithBlock:^{
      pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
      uint64_t count = seen;
      dispatch_sync(me->queue, ^{
        [me interrupted];
      });
      while (me->interrupts) {
          const uint64_t before = count;
          if (![me wait:connection seen:&count]) usleep(100000);
          if (count == before) continue;
          dispatch_sync(me->queue, ^{
            [me interrupted];
          });
      }
    }];
}

- (void)look {
    const unsigned active = hcd_poll(&port.ehci) + (port.slow ? hcd_poll(&port.ohci) : 0);
    for (Endpoint *p in timed)
        [p pumpPackets]; /* a packet may have been too far ahead before */
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now >= lookAt) {
        lookAt = now + 100 * NSEC_PER_MSEC;
        (void)hcd_frame(&port.ehci); /* it counts to 2048 only */
        if (++looks % 10 == 0 && devices.count) [self tellFrame];
        NSError *e = nil;
        IOUSBHostCIPortStateMachine *s = [interface getPortStateMachineForPort:1 error:&e];
        if (s.powered) {
            const bool had = port.connected;
            if (port_look(&port)) {
                LOG("port %u: %s", number, !port.connected ? "unplugged" : !had ? "plugged in" : "changed");
                [self tell:s expected:NO];
            }
        }
    }
    /* Control and bulk transfers are over soon. An input device may take hours: it is asked in its interval, and looking twice
     * in that is enough. */
    uint64_t next = active ? 8 * NSEC_PER_MSEC : 100 * NSEC_PER_MSEC;
    struct hcd *all[] = {&port.ehci, &port.ohci};
    for (int i = 0; i < 2; i++)
        for (struct hcd_pipe *p = all[i]->pipes; p; p = p->next) {
            const struct hcd_config *c = &p->config;
            const uint8_t n = c->interval ? c->interval : 1;
            const uint64_t eighths = c->speed == HCD_HIGH ? 1u << ((n > 16 ? 16 : n) - 1) : 8u * n;
            const uint64_t wait = c->type == HCD_ISOCHRONOUS ? NSEC_PER_MSEC
                                  : c->type != HCD_INTERRUPT ? 100 * NSEC_PER_USEC
                                                             : eighths * 62500u;
            if (p->active && wait < next) next = wait > 100 * NSEC_PER_USEC ? wait : 100 * NSEC_PER_USEC;
        }
    /* The timer is only for lost interrupts then, and for isochronous packets, which do not interrupt. */
    if (interrupts && !timed.count && next < 5 * NSEC_PER_MSEC) next = 5 * NSEC_PER_MSEC;
    [self after:next];
}
- (void)lookByTimer {
    /* An event that nobody has announced? Once in a while that is a race, but not always. */
    if (interrupts && (hcd_events(&port.ehci) | hcd_events(&port.ohci)) && ++unannounced >= 50) {
        LOG("port %u: the interrupts do not come, looking instead", number);
        interrupts = false;
    }
    [self look];
}

- (BOOL)startWithRegisters:(volatile uint8_t *)ehci
                      ohci:(volatile uint8_t *)ohci
                    memory:(void *)va
                        pa:(uint32_t)pa
                      size:(uint32_t)size
                connection:(io_connect_t)connection {
    if (!hcd_memory_init(&memory, va, pa, size) || !port_start(&port, ehci, ohci, 0, &memory)) return NO;
    devices = [NSMutableDictionary new];
    timed = [NSMutableArray new];
    queue = dispatch_queue_create("usb2", dispatch_queue_attr_make_with_qos_class(
                                              DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    const IOUSBHostCIMessage capabilities[] = {
        {.control = IOUSBHostCIMessageTypeControllerCapabilities << IOUSBHostCIMessageControlTypePhase |
                    IOUSBHostCIMessageControlNoResponse | IOUSBHostCIMessageControlValid |
                    1u << IOUSBHostCICapabilitiesMessageControlPortCountPhase,
         .data0 = 2u << IOUSBHostCICapabilitiesMessageData0CommandTimeoutThresholdPhase | /* 4 s */
                  1u << IOUSBHostCICapabilitiesMessageData0ConnectionLatencyPhase},
        {.control = IOUSBHostCIMessageTypePortCapabilities << IOUSBHostCIMessageControlTypePhase |
                    IOUSBHostCIMessageControlNoResponse | IOUSBHostCIMessageControlValid |
                    1u << IOUSBHostCIPortCapabilitiesMessageControlPortNumberPhase, /* type A */
         .data0 = 500u / 8u},
    };
    NSData *described = [NSData dataWithBytes:capabilities length:sizeof capabilities];
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, DISPATCH_TIMER_STRICT, queue);
    __unsafe_unretained Bus *me = self; /* they all live as long as the program */
    dispatch_source_set_event_handler(timer, ^{
      [me lookByTimer];
    });
#ifndef USB2_PRETEND
    [self listen:connection]; /* with the timer, and before there are commands */
#endif
    __block NSError *failure = nil;
    /* On the queue itself: the first command comes at once, and has to wait until `interface` is known. */
    dispatch_sync(queue, ^{
      NSError *e = nil;
      me->interface = [[IOUSBHostControllerInterface alloc] initWithCapabilities:described
          queue:queue
          interruptRateHz:0
          error:&e
          commandHandler:^(IOUSBHostControllerInterface *_, IOUSBHostCIMessage m) {
            [me command:m];
          }
          doorbellHandler:^(IOUSBHostControllerInterface *_, IOUSBHostCIDoorbell *bells, uint32_t count) {
            for (uint32_t i = 0; i < count; i++)
                [me doorbell:bells[i]];
          }
          interestHandler:interest];
      failure = e;
    });
    if (!interface) {
        LOG("port %u: macOS takes no controller: %s", number, failure.localizedDescription.UTF8String);
        return NO;
    }
    dispatch_resume(timer);
    [self after:NSEC_PER_MSEC];
    return YES;
}
@end

static void *map(io_connect_t connection, uint32_t type, uint32_t options) {
    mach_vm_address_t at = 0;
    mach_vm_size_t size = 0;
    return IOConnectMapMemory64(connection, type, mach_task_self(), &at, &size, kIOMapAnywhere | options) ==
                   KERN_SUCCESS
               ? (void *)(uintptr_t)at
               : NULL;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        verbose = argc > 1 && !strcmp(argv[1], "-v");
        const io_service_t service =
            IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(USB2_SERVICE));
        io_connect_t connection = 0;
        struct usb2_info info;
        size_t size = sizeof info;
        if (!service || IOServiceOpen(service, mach_task_self(), 0, &connection) != KERN_SUCCESS ||
            IOConnectCallStructMethod(connection, USB2_QUERY, NULL, 0, &info, &size) != KERN_SUCCESS) {
            LOG("no USB 2 controllers from the kernel, or another malum_usb2d has them");
            return 1;
        }
        uint8_t *pool = map(connection, 0, kIOMapWriteCombineCache);
        static Bus *all[USB2_PORTS];
        unsigned running = 0;
        for (unsigned i = 0; pool && i < info.ports && i < USB2_PORTS; i++) {
            const uint32_t part = info.pool_bytes / info.ports;
            volatile uint8_t *ehci = map(connection, 1 + 2 * i, kIOMapInhibitCache),
                             *ohci = map(connection, 2 + 2 * i, kIOMapInhibitCache);
            Bus *bus = all[i] = [Bus new];
            bus->number = i + 1;
            const BOOL ok = ehci && ohci &&
                            [bus startWithRegisters:ehci
                                               ohci:ohci
                                             memory:pool + i * part
                                                 pa:info.pool_pa + i * part
                                               size:part
                                         connection:connection];
            LOG("port %u: %s%s", i + 1, ok ? "ready" : "does not start",
                bus->interrupts ? ", with interrupts" : "");
            running += ok;
        }
        if (!running) return 1;
        dispatch_main();
    }
}
