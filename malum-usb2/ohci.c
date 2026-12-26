/* OHCI 1.0a. A pipe is an endpoint descriptor in the list of control, of bulk or of interrupt ones, a transfer up to sixteen
 * transfer descriptors. The queue always ends with one more that is empty and becomes the first of the next transfer. In an
 * isochronous pipe each descriptor is a packet and has the number of its frame.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "hcd.h"

#include <string.h>

enum { /* registers by their word */
       REVISION,
       CONTROL,
       COMMAND,
       INT_STATUS,
       INT_ENABLE,
       INT_DISABLE,
       HCCA,
       CURRENT_PERIODIC,
       HEAD_CONTROL,
       CURRENT_CONTROL,
       HEAD_BULK,
       CURRENT_BULK,
       DONE_HEAD,
       FRAME_INTERVAL,
       FRAME_REMAINING,
       FRAME_NUMBER,
       PERIODIC_START,
};
enum {
    CTL_RATIO = 3u,
    CTL_PERIODIC = 1u << 2,
    CTL_CONTROL = 1u << 4,
    CTL_BULK = 1u << 5,
    CTL_OPERATIONAL = 2u << 6
};
enum { CTL_STATE = 3u << 6, CTL_ROUTING = 1u << 8 };
enum { CMD_RESET = 1u << 0, CMD_CONTROL = 1u << 1, CMD_BULK = 1u << 2, CMD_OWNER = 1u << 3 };
enum {
    INT_DONE = 1u << 1,
    INT_FRAME = 1u << 2,
    INT_BROKEN = 1u << 4,
    INT_PORT = 1u << 6,
    INT_OWNER = 1u << 30,
    INT_MASTER = 1u << 31
};

enum { ED_LOW = 1u << 13, ED_TIMED = 1u << 15, ED_SKIP = 1u << 14, ED_HALTED = 1u << 0, ED_TOGGLE = 1u << 1 };
enum { TD_ROUND = 1u << 18, TD_NO_INTERRUPT = 7u << 21, TD_UNTOUCHED = 15u << 28 };
#define PIECE 4096u /* of a descriptor: at most two pages, wherever it begins */
#define PIECES 16u  /* the largest buffer */
#define ITEM 64u

struct ed {
    volatile uint32_t info, tail, head, next;
};
struct td {
    volatile uint32_t info, from, next, end;
    volatile uint16_t packet[8];   /* of an isochronous one: where it begins, then how it ended */
    uint32_t start, size, retired; /* ours: the controller has given it back */
};
_Static_assert(sizeof(struct td) <= ITEM && PIECES <= HCD_FRAMES, "room");
struct hcca {
    volatile uint32_t table[32];
    volatile uint16_t frame, pad;
    volatile uint32_t done;
};

static volatile uint32_t *regs(const struct hcd *hcd) {
    return (volatile uint32_t *)hcd->regs;
}
static bool timed(const struct hcd_pipe *pipe) {
    return pipe->config.type == HCD_ISOCHRONOUS;
}
static uint32_t block_bytes(const struct hcd_pipe *pipe) {
    return (1u + pipe->items) * ITEM;
}
static struct ed *ed_of(const struct hcd_pipe *pipe) {
    return pipe->head;
}
static uint32_t pa(const struct hcd *hcd, const volatile void *va) {
    return hcd_pa(hcd->memory, va);
}
static void *va_of(const struct hcd *hcd, uint32_t address) {
    return hcd->memory->va + (address - hcd->memory->pa);
}

/* The lists of control and bulk pipes begin with an empty descriptor, like those of the interrupt ones. */
static struct ed *before(const struct hcd_pipe *pipe) {
    const struct hcd *hcd = pipe->hcd;
    return pipe->config.type == HCD_CONTROL ? hcd->control_list
           : pipe->config.type == HCD_BULK  ? hcd->bulk_list
                                            : hcd->node[hcd_node(pipe->level, pipe->phase)];
}

static void describe(struct hcd_pipe *pipe) {
    const struct hcd_config *c = &pipe->config;
    /* the direction of a control pipe's transfers comes with each descriptor */
    ed_of(pipe)->info = c->address | (uint32_t)c->endpoint << 7 |
                        (c->type == HCD_CONTROL ? 0u
                         : c->in                ? 2u << 11
                                                : 1u << 11) |
                        (c->speed == HCD_LOW ? ED_LOW : 0u) | (timed(pipe) ? ED_TIMED : 0u) |
                        (uint32_t)c->max_packet << 16;
}

static bool open(struct hcd_pipe *pipe) {
    struct hcd *hcd = pipe->hcd;
    pipe->items = (timed(pipe) ? HCD_FRAMES : PIECES) + 1u;
    uint8_t *block = hcd_alloc(hcd->memory, block_bytes(pipe));
    if (!block) return false;
    pipe->head = block;
    for (uint32_t i = 0; i < pipe->items; i++) {
        struct td *td = pipe->item[i] = block + ITEM * (1u + i);
        td->retired = 1;
    }
    pipe->first = 0;
    if (pipe->config.type == HCD_INTERRUPT)
        hcd_place(hcd, pipe, pipe->config.interval ? pipe->config.interval : 1u);
    struct ed *ed = ed_of(pipe), *list = before(pipe);
    /* The isochronous ones are to be the last of the list that all frames end with (level 0). */
    while (timed(pipe) && list->next)
        list = va_of(hcd, list->next & ~15u);
    describe(pipe);
    ed->head = ed->tail = pa(hcd, pipe->item[0]);
    ed->next = list->next;
    hcd_barrier();
    list->next = pa(hcd, ed);
    hcd_barrier();
    if (pipe->config.type == HCD_INTERRUPT)
        for (uint32_t f = pipe->phase; f < 32u; f += 1u << pipe->level)
            hcd->load[f]++;
    return true;
}

/* What the controller has given back: a list, the newest first, once per frame at most. It writes the next one only after the
 * last one was acknowledged. */
static void finish(struct hcd *hcd) {
    volatile uint32_t *r = regs(hcd);
    struct hcca *hcca = hcd->periodic;
    if (!(r[INT_STATUS] & INT_DONE)) return;
    hcd_barrier();
    uint32_t at = hcca->done & ~15u;
    hcca->done = 0;
    hcd_barrier();
    r[INT_STATUS] = INT_DONE;
    (void)r[INT_STATUS];
    while (at) {
        struct td *td = va_of(hcd, at);
        at = td->next & ~15u;
        td->retired = 1;
    }
}

static struct td *nth(const struct hcd_pipe *pipe, uint32_t n) {
    return pipe->item[(pipe->first + n) % pipe->items];
}

/* The controller leaves the pipe alone from the next frame on. */
static void pause_pipe(struct hcd_pipe *pipe) {
    struct hcd *hcd = pipe->hcd;
    ed_of(pipe)->info |= ED_SKIP;
    hcd_barrier();
    /* three frames, in which it also gives back what it has finished */
    for (unsigned t = 0; t < 6u; t++) {
        hcd_delay_us(500);
        finish(hcd);
    }
}

/* Take what is left out of the queue, which is paused or halted. */
static void empty(struct hcd_pipe *pipe, bool toggle) {
    struct ed *ed = ed_of(pipe);
    const uint32_t keep = toggle ? 0u : ed->head & ED_TOGGLE;
    for (uint32_t i = 0; i < pipe->items; i++)
        ((struct td *)pipe->item[i])->retired = 1;
    pipe->first = (pipe->first + pipe->chunk_items) % pipe->items;
    pipe->chunk_items = 0;
    ed->tail = pa(pipe->hcd, pipe->item[pipe->first]);
    hcd_barrier();
    ed->head = ed->tail | keep;
    hcd_barrier();
}

static void close(struct hcd_pipe *pipe) {
    struct hcd *hcd = pipe->hcd;
    struct ed *ed = ed_of(pipe), *list = before(pipe);
    pause_pipe(pipe);
    while ((list->next & ~15u) != pa(hcd, ed))
        list = va_of(hcd, list->next & ~15u);
    list->next = ed->next;
    hcd_barrier();
    hcd_delay_us(2000);
    finish(hcd);
    if (pipe->config.type == HCD_INTERRUPT)
        for (uint32_t f = pipe->phase; f < 32u; f += 1u << pipe->level)
            hcd->load[f]--;
    hcd_free(hcd->memory, pipe->head, block_bytes(pipe));
}

static void start(struct hcd_pipe *pipe, enum hcd_stage stage, uint32_t size) {
    struct hcd *hcd = pipe->hcd;
    const uint32_t kind = stage == HCD_SETUP ? 0u : stage == HCD_IN || stage == HCD_STATUS_IN ? 2u : 1u;
    uint32_t toggle = 0; /* 0: the pipe's */
    if (pipe->config.type == HCD_CONTROL) {
        toggle = stage == HCD_SETUP ? 2u : 3u;
        if (toggle == 3u && pipe->done && pipe->done / pipe->config.max_packet % 2u != 0u) toggle = 2u;
    }
    /* A descriptor has whole packets, and the buffer begins with a page: 4096 bytes of 1023 would end within one. */
    const uint32_t most = PIECE / pipe->config.max_packet * pipe->config.max_packet;
    uint32_t n = 0, at = 0;
    do {
        struct td *td = nth(pipe, n);
        const uint32_t part = size - at < most ? size - at : most;
        td->retired = 0;
        td->start = part ? pipe->buffer_pa + at : 0u;
        td->size = part;
        td->from = td->start;
        td->end = part ? td->start + part - 1u : 0u;
        td->next = pa(hcd, nth(pipe, n + 1u));
        at += part;
        /* A short packet stops the queue, but at its end it may do so. It is reported at once, wherever it comes: by the book
         * the controller does so in any case, but QEMU's does not. */
        const uint32_t end = at == size ? TD_ROUND : kind == 2u ? 0u : TD_NO_INTERRUPT;
        td->info = kind << 19 | (toggle ? toggle << 24 : 0u) | TD_UNTOUCHED | end;
        toggle = 0; /* it goes on in the pipe */
        n++;
    } while (at < size);
    pipe->chunk_items = n;
    hcd_barrier();
    ed_of(pipe)->tail = pa(hcd, nth(pipe, n));
    hcd_barrier();
    if (pipe->config.type == HCD_CONTROL) regs(hcd)[COMMAND] = CMD_CONTROL;
    if (pipe->config.type == HCD_BULK) regs(hcd)[COMMAND] = CMD_BULK;
}

static uint32_t moved(const struct td *td) {
    const uint32_t from = td->from;
    return from ? from - td->start : td->size;
}

static bool poll(struct hcd_pipe *pipe, enum hcd_status *status, uint32_t *length) {
    uint32_t sum = 0;
    for (uint32_t n = 0; n < pipe->chunk_items; n++) {
        const struct td *td = nth(pipe, n);
        if (!td->retired) return false;
        const uint32_t code = td->info >> 28;
        sum += moved(td);
        if (code == 0 && moved(td) == td->size) continue;
        if (code != 0) {
            /* 9: a short packet before the end of the transfer, which is none of an error. The queue stands still. */
            *status = code == 9                 ? HCD_OK
                      : code == 4               ? HCD_STALL
                      : code == 8 || code == 12 ? HCD_BABBLE
                                                : HCD_ERROR;
            const bool keep_halted = *status != HCD_OK;
            const uint32_t toggle = ed_of(pipe)->head & ED_TOGGLE;
            empty(pipe, false);
            ed_of(pipe)->head |= toggle | (keep_halted ? ED_HALTED : 0u);
            *length = sum;
            return true;
        }
        break; /* a short one at the end */
    }
    pipe->first = (pipe->first + pipe->chunk_items) % pipe->items;
    pipe->chunk_items = 0;
    *length = sum;
    return true;
}

static uint32_t stop(struct hcd_pipe *pipe) {
    uint32_t sum = 0;
    pause_pipe(pipe);
    for (uint32_t n = 0; n < pipe->chunk_items; n++) {
        const struct td *td = nth(pipe, n);
        sum += moved(td);
        if (!td->retired || moved(td) != td->size) break;
    }
    empty(pipe, false);
    ed_of(pipe)->info &= ~(uint32_t)ED_SKIP;
    return sum;
}

static void clear(struct hcd_pipe *pipe, bool toggle) {
    empty(pipe, toggle);
}

static void update(struct hcd_pipe *pipe) {
    pause_pipe(pipe);
    describe(pipe); /* without ED_SKIP */
    hcd_barrier();
}

static void packet(struct hcd_pipe *pipe, const struct hcd_packet *p) {
    struct hcd *hcd = pipe->hcd;
    struct td *td = nth(pipe, pipe->chunk_items);
    const uint32_t start = pipe->buffer_pa + hcd_packet_offset(pipe, p); /* begins a page */
    const uint32_t now = regs(hcd)[FRAME_NUMBER], ahead = ((uint32_t)p->frame - now) & 0x7ffu;
    td->retired = 0;
    td->info = ((now + ahead) & 0xffffu) | TD_UNTOUCHED;
    td->from = start & ~4095u;
    td->packet[0] = (uint16_t)(0xe000u | (start & 4095u));
    td->end = start + p->length - 1u;
    td->next = pa(hcd, nth(pipe, pipe->chunk_items + 1u));
    pipe->chunk_items++;
    hcd_barrier();
    ed_of(pipe)->tail = td->next;
    hcd_barrier();
}

static bool packet_over(struct hcd_pipe *pipe, const struct hcd_packet *p, enum hcd_status *status,
                        uint32_t *length) {
    const struct td *td = nth(pipe, 0);
    if (!td->retired) return false;
    const uint32_t code = td->info >> 28, own = td->packet[0] >> 12;
    pipe->first = (pipe->first + 1u) % pipe->items;
    pipe->chunk_items--;
    /* 8: its frame was over before the controller came to it. 9: shorter than asked for, as usual. */
    *status = code == 8 || own >= 14 ? HCD_MISSED
              : own == 0 || own == 9 ? HCD_OK
              : own == 8             ? HCD_BABBLE
                                     : HCD_ERROR;
    *length = *status != HCD_OK ? 0u : pipe->config.in ? td->packet[0] & 0x7ffu : p->length;
    return true;
}

static void packets_stop(struct hcd_pipe *pipe) {
    pause_pipe(pipe);
    empty(pipe, false);
    ed_of(pipe)->info &= ~(uint32_t)ED_SKIP;
}

static uint32_t frame(struct hcd *hcd) {
    return regs(hcd)[FRAME_NUMBER];
}

static unsigned events(struct hcd *hcd) {
    volatile uint32_t *r = regs(hcd);
    const uint32_t status = r[INT_STATUS] & (INT_DONE | INT_BROKEN | INT_PORT);
    if (status & INT_DONE) finish(hcd);                                   /* it clears that one */
    if (status & ~INT_DONE) r[INT_STATUS] = status & ~(uint32_t)INT_DONE; /* cleared by writing 1 */
    return (status & INT_DONE ? HCD_DONE : 0u) | (status & INT_PORT ? HCD_PORT : 0u) |
           (status & INT_BROKEN ? HCD_BROKEN : 0u);
}
static void interrupts(struct hcd *hcd, bool on) {
    regs(hcd)[on ? INT_ENABLE : INT_DISABLE] = INT_MASTER | INT_DONE | INT_BROKEN | INT_PORT;
}

/* It interrupts at the beginning of a frame. */
static void interrupt_test(struct hcd *hcd, bool begin) {
    volatile uint32_t *r = regs(hcd);
    r[INT_DISABLE] = INT_MASTER | INT_FRAME;
    r[INT_STATUS] = INT_FRAME;
    if (begin) r[INT_ENABLE] = INT_MASTER | INT_FRAME;
}

static const struct hcd_ops kOps = {open,         close,  start,      stop,          poll,   clear,
                                    update,       finish, frame,      NULL,          packet, packet_over,
                                    packets_stop, events, interrupts, interrupt_test};

bool ohci_start(struct hcd *hcd, volatile uint8_t *at, struct hcd_memory *memory) {
    memset(hcd, 0, sizeof *hcd);
    hcd->ops = &kOps;
    hcd->regs = at;
    hcd->memory = memory;
    volatile uint32_t *r = regs(hcd);
    if ((r[REVISION] & 0xffu) != 0x10u) return false;
    if (r[CONTROL] & CTL_ROUTING) { /* a BIOS has it */
        r[COMMAND] = CMD_OWNER;
        for (unsigned t = 0; t < 500u && r[CONTROL] & CTL_ROUTING; t++)
            hcd_delay_us(1000);
    }
    r[INT_DISABLE] = ~0u;
    r[CONTROL] = 0; /* reset on the bus, for the devices */
    (void)r[CONTROL];
    hcd_delay_us(50000);
    r[COMMAND] = CMD_RESET;
    for (unsigned t = 0; r[COMMAND] & CMD_RESET; t++) {
        if (t == 100u) return false;
        hcd_delay_us(10);
    }

    struct hcca *hcca = hcd_alloc(memory, 256);
    uint8_t *lists = hcd_alloc(memory, 65u * 16u);
    if (!hcca || !lists) return false;
    for (uint32_t i = 0; i < 65u; i++) {
        struct ed *ed = (struct ed *)lists + i;
        ed->info = ED_SKIP;
        if (i < 63u) hcd->node[i] = ed;
    }
    hcd->control_list = (struct ed *)lists + 63;
    hcd->bulk_list = (struct ed *)lists + 64;
    for (uint32_t level = 1; level < 6u; level++)
        for (uint32_t phase = 0; phase < 1u << level; phase++)
            ((struct ed *)hcd->node[hcd_node(level, phase)])->next =
                pa(hcd, hcd->node[hcd_node(level - 1u, phase % (1u << (level - 1u)))]);
    for (uint32_t f = 0; f < 32u; f++)
        hcca->table[f] = pa(hcd, hcd->node[hcd_node(5, f)]);
    hcd->periodic = hcca;
    hcd_barrier();

    /* The reset left the controller suspended, and within 2 ms it has to be on again. */
    r[HCCA] = pa(hcd, hcca);
    r[HEAD_CONTROL] = pa(hcd, hcd->control_list);
    r[HEAD_BULK] = pa(hcd, hcd->bulk_list);
    r[FRAME_INTERVAL] = (~r[FRAME_INTERVAL] & 1u << 31) | (((11999u - 210u) * 6u / 7u) << 16) | 11999u;
    r[PERIODIC_START] = 11999u * 9u / 10u;
    r[CONTROL] = CTL_RATIO | CTL_PERIODIC | CTL_CONTROL | CTL_BULK | CTL_OPERATIONAL;
    r[INT_STATUS] = ~0u;
    if ((r[CONTROL] & CTL_STATE) != CTL_OPERATIONAL) return false;
    /* It writes the number of each frame into the memory: so it reaches that. */
    const uint16_t first = hcca->frame;
    for (unsigned t = 0; t < 40u && hcca->frame == first; t++)
        hcd_delay_us(500);
    return hcca->frame != first;
}
