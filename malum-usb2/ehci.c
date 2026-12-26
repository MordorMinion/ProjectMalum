/* EHCI 1.0. Control and bulk pipes are in a ring that the controller goes round all the time (asynchronous), interrupt pipes in
 * lists that begin at a table of frames (periodic). A pipe is a queue head, a transfer up to four descriptors. An isochronous
 * pipe has a descriptor for each frame instead, in front of that frame's list.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "hcd.h"

#include <string.h>

/* capability registers, then operational ones by their word */
enum { CAPLENGTH = 0x00, HCCPARAMS = 0x08 };
enum { USBCMD, USBSTS, USBINTR, FRINDEX, SEGMENT, PERIODIC, ASYNC, CONFIGFLAG = 0x10 };
enum {
    CMD_RUN = 1u << 0,
    CMD_RESET = 1u << 1,
    CMD_PERIODIC = 1u << 4,
    CMD_ASYNC = 1u << 5,
    CMD_DOORBELL = 1u << 6
};
enum { STS_DONE = 3u << 0, STS_PORT = 1u << 2, STS_BROKEN = 1u << 4 };
enum { STS_ADVANCE = 1u << 5, STS_HALTED = 1u << 12, STS_ALL = 0x3fu };

enum { LINK_END = 1u, LINK_TIMED = 0u, LINK_QH = 2u, LINK_SPLIT = 4u };
enum {
    QTD_PING = 1u << 0,
    QTD_MISSED = 1u << 2,
    QTD_TRANSACTION = 1u << 3,
    QTD_BABBLE = 1u << 4,
    QTD_BUFFER = 1u << 5,
    QTD_HALTED = 1u << 6,
    QTD_ACTIVE = 1u << 7,
    QTD_ERRORS3 = 3u << 10,
    QTD_INTERRUPT = 1u << 15,
    QTD_TOGGLE = 1u << 31,
};
#define PIECE 16384u /* of a descriptor: at most five pages, wherever it begins */

/* Both with the words for 64-bit addresses, which stay 0 */
struct qtd {
    volatile uint32_t next, alternate, token, buffer[5], high[5];
};
struct qh {
    volatile uint32_t link, info, split, current;
    struct qtd overlay;
};

/* A frame of an isochronous pipe at high speed: up to eight packets. Slower ones behind a hub have one, which goes to the hub in
 * parts of 188 bytes, or comes from it so. Each in 128 bytes, with a note at the end. */
struct timed {
    volatile uint32_t next, packet[8], buffer[7], high[7];
};
struct split {
    volatile uint32_t next, endpoint, masks, state, buffer[2], back, high[2];
};
struct frame_item {
    union {
        volatile uint32_t next;
        struct timed timed;
        struct split split;
    };
    uint32_t frame, linked;
};
#define FRAME_ITEM 128u
_Static_assert(sizeof(struct frame_item) <= FRAME_ITEM, "room");
enum { TIMED_ACTIVE = 1u << 31, TIMED_BABBLE = 1u << 29, TIMED_ERRORS = 5u << 28 };
enum { SPLIT_ACTIVE = 1u << 7, SPLIT_BABBLE = 1u << 4, SPLIT_MISSED = 1u << 2, SPLIT_ERRORS = 0x68u };

static bool timed(const struct hcd_pipe *pipe) {
    return pipe->config.type == HCD_ISOCHRONOUS;
}
static struct qh *head_of(const struct hcd_pipe *pipe) {
    return pipe->head;
}
static uint32_t pa(const struct hcd *hcd, const volatile void *va) {
    return hcd_pa(hcd->memory, va);
}
static bool periodic(const struct hcd_pipe *pipe) {
    return pipe->config.type == HCD_INTERRUPT;
}

static bool wait_for(volatile uint32_t *reg, uint32_t mask, uint32_t value, uint32_t ms) {
    for (uint32_t t = 0; t < ms * 20u; t++) {
        if ((*reg & mask) == value) return true;
        hcd_delay_us(50);
    }
    return (*reg & mask) == value;
}

static void idle(struct qh *qh) {
    qh->overlay.next = LINK_END;
    qh->overlay.alternate = LINK_END;
    qh->overlay.token = 0;
}

static void link_pipe(struct hcd_pipe *pipe) {
    struct hcd *hcd = pipe->hcd;
    struct qh *qh = head_of(pipe),
              *before = periodic(pipe) ? hcd->node[hcd_node(pipe->level, pipe->phase)] : hcd->async;
    qh->link = before->link;
    hcd_barrier();
    before->link = pa(hcd, qh) | LINK_QH;
    hcd_barrier();
    pipe->linked = true;
    if (periodic(pipe))
        for (uint32_t f = pipe->phase; f < 32u; f += 1u << pipe->level)
            hcd->load[f]++;
}

/* Afterwards the controller does not touch the queue head and its descriptors any more. */
static void unlink_pipe(struct hcd_pipe *pipe) {
    struct hcd *hcd = pipe->hcd;
    if (!pipe->linked) return;
    struct qh *qh = head_of(pipe),
              *before = periodic(pipe) ? hcd->node[hcd_node(pipe->level, pipe->phase)] : hcd->async;
    while ((before->link & ~31u) != pa(hcd, qh))
        before = (struct qh *)(hcd->memory->va + ((before->link & ~31u) - hcd->memory->pa));
    before->link = qh->link;
    hcd_barrier();
    pipe->linked = false;
    if (periodic(pipe)) {
        for (uint32_t f = pipe->phase; f < 32u; f += 1u << pipe->level)
            hcd->load[f]--;
        hcd_delay_us(2000); /* the frame it may be in, and one more that it may have read ahead */
        return;
    }
    hcd->op[USBSTS] = STS_ADVANCE;
    hcd->op[USBCMD] |= CMD_DOORBELL;
    (void)wait_for(&hcd->op[USBSTS], STS_ADVANCE, STS_ADVANCE, 20);
    hcd->op[USBSTS] = STS_ADVANCE;
}

static void describe(struct hcd_pipe *pipe) {
    const struct hcd_config *c = &pipe->config;
    struct qh *qh = head_of(pipe);
    const bool high = c->speed == HCD_HIGH, control = c->type == HCD_CONTROL;
    /* the data toggle of a control pipe comes with each descriptor */
    qh->info = c->address | (uint32_t)c->endpoint << 8 | (uint32_t)c->speed << 12 |
               (control ? 1u << 14 : 0u) | (uint32_t)c->max_packet << 16 | (control && !high ? 1u << 27 : 0u);
    uint32_t split = (uint32_t)(c->mult ? c->mult : 1) << 30;
    if (!high) split |= (uint32_t)c->hub << 16 | (uint32_t)c->hub_port << 23;
    if (periodic(pipe)) {
        /* Which of the frame's eight parts: at high speed bInterval counts them. A split transaction starts in one and is
         * asked for in the third to fifth after it. */
        const uint32_t parts = high ? 1u << ((c->interval ? c->interval : 1) - 1) : 8u;
        split |= !high        ? 0x1c01u
                 : parts == 1 ? 0xffu
                 : parts == 2 ? 0x55u
                 : parts == 4 ? 0x11u
                              : 1u << pipe->phase % 8u;
    }
    qh->split = split;
}

static bool open(struct hcd_pipe *pipe) {
    struct hcd *hcd = pipe->hcd;
    if (timed(pipe)) {
        uint8_t *items = pipe->head = hcd_alloc(hcd->memory, FRAME_ITEM * HCD_FRAMES);
        for (uint32_t i = 0; items && i < HCD_FRAMES; i++)
            pipe->item[i] = items + FRAME_ITEM * i;
        return items != NULL;
    }
    /* the queue head and four descriptors, each in 64 bytes of its own */
    uint8_t *block = hcd_alloc(hcd->memory, 512);
    if (!block) return false;
    pipe->head = block;
    pipe->items = 4;
    for (uint32_t i = 0; i < 4u; i++)
        pipe->item[i] = block + 128 + 64u * i;
    if (periodic(pipe)) {
        const uint8_t n = pipe->config.interval ? pipe->config.interval : 1;
        const uint32_t frames = pipe->config.speed == HCD_HIGH ? (1u << (n > 16 ? 15 : n - 1)) / 8u : n;
        hcd_place(hcd, pipe, frames ? frames : 1u);
    }
    describe(pipe);
    idle(head_of(pipe));
    link_pipe(pipe);
    return true;
}

static void close(struct hcd_pipe *pipe) {
    if (timed(pipe)) { /* its packets were taken back before */
        hcd_free(pipe->hcd->memory, pipe->head, FRAME_ITEM * HCD_FRAMES);
        return;
    }
    unlink_pipe(pipe);
    hcd_free(pipe->hcd->memory, pipe->head, 512);
}

static void start(struct hcd_pipe *pipe, enum hcd_stage stage, uint32_t size) {
    struct hcd *hcd = pipe->hcd;
    struct qh *qh = head_of(pipe);
    const uint32_t kind = stage == HCD_SETUP ? 2u : stage == HCD_IN || stage == HCD_STATUS_IN ? 1u : 0u;
    if (!pipe->linked) link_pipe(pipe);
    /* Of a control pipe only: a setup packet has toggle 0, what follows begins with 1. The data stage is longer than the
     * buffer at times, and then goes on where it was. */
    bool toggle = pipe->config.type == HCD_CONTROL && stage != HCD_SETUP;
    if (toggle && pipe->done) toggle = pipe->done / pipe->config.max_packet % 2u == 0u;
    uint32_t n = 0, at = 0;
    do {
        struct qtd *qtd = pipe->item[n];
        const uint32_t part = size - at < PIECE ? size - at : PIECE, from = pipe->buffer_pa + at;
        qtd->token = QTD_ACTIVE | kind << 8 | QTD_ERRORS3 | part << 16 | (toggle ? QTD_TOGGLE : 0u);
        qtd->buffer[0] = from;
        for (uint32_t p = 1; p < 5u; p++)
            qtd->buffer[p] = (from & ~4095u) + 4096u * p;
        at += part;
        qtd->next = at < size ? pa(hcd, pipe->item[n + 1u]) : LINK_END;
        /* after a short packet the controller goes to one that is not active: the rest does not start */
        qtd->alternate = pa(hcd, hcd->inactive);
        n++;
    } while (at < size);
    ((struct qtd *)pipe->item[n - 1u])->token |= QTD_INTERRUPT;
    pipe->chunk_items = n;
    hcd_barrier();
    /* In this order: the controller may look at any time. While `alternate` says stop, the old `next` is not taken. */
    qh->overlay.next = LINK_END;
    hcd_barrier();
    qh->overlay.alternate = LINK_END;
    qh->overlay.token &= QTD_TOGGLE | QTD_PING;
    hcd_barrier();
    qh->overlay.next = pa(hcd, pipe->item[0]);
    hcd_barrier();
}

/* The bytes that a descriptor has moved */
static uint32_t moved(const struct hcd_pipe *pipe, uint32_t n, uint32_t token) {
    const uint32_t size = pipe->chunk - n * PIECE < PIECE ? pipe->chunk - n * PIECE : PIECE;
    const uint32_t left = token >> 16 & 0x7fffu;
    return left < size ? size - left : 0u;
}

static bool poll(struct hcd_pipe *pipe, enum hcd_status *status, uint32_t *length) {
    uint32_t sum = 0;
    for (uint32_t n = 0; n < pipe->chunk_items; n++) {
        const uint32_t token = ((struct qtd *)pipe->item[n])->token;
        if (token & QTD_ACTIVE) return false;
        sum += moved(pipe, n, token);
        if (token & QTD_HALTED) {
            *status = token & QTD_BABBLE ? HCD_BABBLE
                      : token & (QTD_TRANSACTION | QTD_BUFFER | QTD_MISSED) || !(token & QTD_ERRORS3)
                          ? HCD_ERROR
                          : HCD_STALL;
            break;
        }
        if (token >> 16 & 0x7fffu) break; /* a short packet ends it */
    }
    hcd_barrier();
    *length = sum;
    return true;
}

static uint32_t stop(struct hcd_pipe *pipe) {
    struct qh *qh = head_of(pipe);
    unlink_pipe(pipe);
    /* What is done of the descriptor it is at is in the queue head only. */
    uint32_t sum = 0;
    for (uint32_t n = 0; n < pipe->chunk_items; n++) {
        uint32_t token = ((struct qtd *)pipe->item[n])->token;
        const bool here = (token & QTD_ACTIVE) && (qh->current & ~31u) == pa(pipe->hcd, pipe->item[n]);
        if (here)
            token = qh->overlay.token;
        else if (token & QTD_ACTIVE)
            break;
        sum += moved(pipe, n, token);
        if (here || token & QTD_HALTED || token >> 16 & 0x7fffu) break;
    }
    const uint32_t toggle = qh->overlay.token & QTD_TOGGLE;
    idle(qh);
    qh->overlay.token = toggle;
    return sum;
}

static void clear(struct hcd_pipe *pipe, bool toggle) {
    struct qh *qh = head_of(pipe);
    if (timed(pipe)) return;
    unlink_pipe(pipe);
    const uint32_t keep = toggle ? 0u : qh->overlay.token & QTD_TOGGLE;
    idle(qh);
    qh->overlay.token = keep;
}

static void update(struct hcd_pipe *pipe) {
    if (timed(pipe)) return;
    unlink_pipe(pipe);
    describe(pipe);
}

static uint32_t eighth(struct hcd *hcd) {
    return hcd->op[FRINDEX] & 0x3fffu;
}

/* ---- isochronous ---- */

static volatile uint32_t *list_of(const struct hcd *hcd, uint32_t frame) {
    return (volatile uint32_t *)hcd->periodic + frame % 1024u;
}

/* Its frame is over, or two frames pass before it is used again. All kinds of descriptors begin with their link. */
static void take_out(struct hcd_pipe *pipe, struct frame_item *item) {
    struct hcd *hcd = pipe->hcd;
    if (!item->linked) return;
    volatile uint32_t *link = list_of(hcd, item->frame);
    while ((*link & ~31u) != pa(hcd, item))
        link = (volatile uint32_t *)(hcd->memory->va + ((*link & ~31u) - hcd->memory->pa));
    *link = item->next;
    item->linked = 0;
    hcd_barrier();
}

static void packet(struct hcd_pipe *pipe, const struct hcd_packet *p) {
    struct hcd *hcd = pipe->hcd;
    const struct hcd_config *c = &pipe->config;
    struct frame_item *item = pipe->item[p->frame % HCD_FRAMES];
    const uint32_t at = pipe->buffer_pa + hcd_packet_offset(pipe, p), frame = (uint32_t)p->frame;
    const bool fresh = !item->linked || item->frame != frame;
    if (fresh) take_out(pipe, item);
    if (c->speed == HCD_HIGH) {
        struct timed *t = &item->timed;
        const uint32_t base = pipe->buffer_pa + (uint32_t)(p->frame % HCD_FRAMES) * pipe->frame_bytes;
        if (fresh) {
            for (uint32_t i = 0; i < 8u; i++)
                t->packet[i] = 0;
            for (uint32_t i = 0; i < 7u; i++)
                t->buffer[i] = base + 4096u * i, t->high[i] = 0;
            t->buffer[0] |= c->address | (uint32_t)c->endpoint << 8;
            t->buffer[1] |= c->max_packet | (c->in ? 1u << 11 : 0u);
            t->buffer[2] |= c->mult ? c->mult : 1u;
        }
        hcd_barrier();
        t->packet[p->part] =
            TIMED_ACTIVE | p->length << 16 | ((at >> 12) - (base >> 12)) << 12 | (at & 4095u);
    } else {
        struct split *s = &item->split;
        const uint32_t parts = p->length > 188u ? (p->length + 187u) / 188u : 1u;
        /* OUT: a part in each of the frame's eighths from the first on. IN: asked for in the first, and the answer is fetched from
         * the third on, for as long as it can take. */
        const uint32_t most = (c->max_packet + 187u) / 188u;
        s->endpoint = c->address | (uint32_t)c->endpoint << 8 | (uint32_t)c->hub << 16 |
                      (uint32_t)c->hub_port << 24 | (c->in ? 1u << 31 : 0u);
        s->masks = c->in ? 1u | (((1u << (most + 2u)) - 1u) << 2 & 0xffu) << 8 : (1u << parts) - 1u;
        s->buffer[0] = at;
        s->buffer[1] = (at & ~4095u) + 4096u;
        s->buffer[1] |= c->in ? 0u : parts | (parts > 1u ? 1u << 3 : 0u);
        s->back = LINK_END;
        s->high[0] = s->high[1] = 0;
        s->state = SPLIT_ACTIVE | p->length << 16;
    }
    hcd_barrier();
    if (!fresh) return;
    item->frame = frame;
    item->next = *list_of(hcd, frame);
    item->linked = 1;
    hcd_barrier();
    *list_of(hcd, frame) = pa(hcd, item) | (c->speed == HCD_HIGH ? LINK_TIMED : LINK_SPLIT);
    hcd_barrier();
}

static bool packet_over(struct hcd_pipe *pipe, const struct hcd_packet *p, enum hcd_status *status,
                        uint32_t *length) {
    const struct frame_item *item = pipe->item[p->frame % HCD_FRAMES];
    const bool high = pipe->config.speed == HCD_HIGH, in = pipe->config.in;
    const uint32_t state = high ? item->timed.packet[p->part] : item->split.state;
    if (state & (high ? (uint32_t)TIMED_ACTIVE : (uint32_t)SPLIT_ACTIVE)) {
        /* the controller did not come to it, or stopped in the middle of a split one */
        *status = HCD_MISSED;
        return hcd_frame(pipe->hcd) > p->frame + 1u;
    }
    hcd_barrier();
    if (high) {
        *status = state & TIMED_BABBLE ? HCD_BABBLE : state & (uint32_t)TIMED_ERRORS ? HCD_ERROR : HCD_OK;
        *length = in ? state >> 16 & 0xfffu : p->length;
    } else {
        const uint32_t left = state >> 16 & 0x3ffu;
        *status = state & SPLIT_BABBLE   ? HCD_BABBLE
                  : state & SPLIT_MISSED ? HCD_MISSED
                  : state & SPLIT_ERRORS ? HCD_ERROR
                                         : HCD_OK;
        *length = in ? (left < p->length ? p->length - left : 0u) : p->length;
    }
    if (*status != HCD_OK && !in) *length = 0;
    return true;
}

static void packets_stop(struct hcd_pipe *pipe) {
    for (uint32_t i = 0; i < HCD_FRAMES; i++)
        take_out(pipe, pipe->item[i]);
    hcd_delay_us(2000);
}

static uint32_t frame(struct hcd *hcd) {
    return hcd->op[FRINDEX] >> 3;
}

static unsigned events(struct hcd *hcd) {
    const uint32_t status = hcd->op[USBSTS] & (STS_DONE | STS_PORT | STS_BROKEN);
    if (status) hcd->op[USBSTS] = status; /* cleared by writing 1 */
    return (status & STS_DONE ? HCD_DONE : 0u) | (status & STS_PORT ? HCD_PORT : 0u) |
           (status & STS_BROKEN ? HCD_BROKEN : 0u);
}
static void interrupts(struct hcd *hcd, bool on) {
    hcd->op[USBINTR] = on ? STS_DONE | STS_PORT | STS_BROKEN : 0u;
}

/* It interrupts when it has gone round the ring. */
static void interrupt_test(struct hcd *hcd, bool begin) {
    hcd->op[USBINTR] = 0;
    hcd->op[USBSTS] = STS_ADVANCE;
    if (!begin) return;
    hcd->op[USBINTR] = STS_ADVANCE;
    hcd->op[USBCMD] |= CMD_DOORBELL;
}

static const struct hcd_ops kOps = {open,         close,  start,      stop,          poll,   clear,
                                    update,       NULL,   frame,      eighth,        packet, packet_over,
                                    packets_stop, events, interrupts, interrupt_test};

/* A queue head that does nothing but lead to the next one */
static struct qh *make_node(struct hcd *hcd) {
    struct qh *qh = hcd_alloc(hcd->memory, 256);
    if (!qh) return NULL;
    qh->info = 1u << 13 | 64u << 16;
    qh->split = 1u << 30;
    idle(qh);
    qh->overlay.token = QTD_HALTED;
    qh->link = LINK_END;
    return qh;
}

bool ehci_start(struct hcd *hcd, volatile uint8_t *regs, struct hcd_memory *memory) {
    memset(hcd, 0, sizeof *hcd);
    hcd->ops = &kOps;
    hcd->regs = regs;
    hcd->memory = memory;
    hcd->op = (volatile uint32_t *)(regs + (*(volatile uint32_t *)(regs + CAPLENGTH) & 0xffu));
    volatile uint32_t *op = hcd->op;
    op[USBCMD] &= ~(uint32_t)CMD_RUN;
    (void)wait_for(&op[USBSTS], STS_HALTED, STS_HALTED, 20);
    op[USBCMD] = CMD_RESET;
    if (!wait_for(&op[USBCMD], CMD_RESET, 0u, 250)) return false;

    struct qtd *inactive = hcd_alloc(memory, 256);
    uint32_t *table = hcd_alloc(memory, 4096);
    struct qh *async = make_node(hcd);
    if (!inactive || !table || !async) return false;
    inactive->next = inactive->alternate = LINK_END;
    hcd->inactive = inactive;
    for (uint32_t level = 0; level < 6u; level++)
        for (uint32_t phase = 0; phase < 1u << level; phase++) {
            struct qh *qh = hcd->node[hcd_node(level, phase)] = make_node(hcd);
            if (!qh) return false;
            /* every 32nd frame leads to every 16th, and so on */
            if (level)
                qh->link = pa(hcd, hcd->node[hcd_node(level - 1u, phase % (1u << (level - 1u)))]) | LINK_QH;
        }
    for (uint32_t f = 0; f < 1024u; f++)
        table[f] = pa(hcd, hcd->node[hcd_node(5, f % 32u)]) | LINK_QH;
    hcd->periodic = table;
    async->info |= 1u << 15; /* the ring's head */
    async->link = pa(hcd, async) | LINK_QH;
    hcd->async = async;
    hcd_barrier();

    if (*(volatile uint32_t *)(regs + HCCPARAMS) & 1u) op[SEGMENT] = 0;
    op[USBINTR] = 0;
    op[PERIODIC] = pa(hcd, table);
    op[ASYNC] = pa(hcd, async);
    op[USBSTS] = STS_ALL;
    op[USBCMD] =
        1u << 16 | CMD_PERIODIC | CMD_ASYNC | CMD_RUN; /* interrupts as soon as in the next microframe */
    op[CONFIGFLAG] = 1;
    if (!wait_for(&op[USBSTS], STS_HALTED, 0u, 20)) return false;
    /* It answers this after it has gone round the ring in the memory: so it reaches that. */
    op[USBCMD] |= CMD_DOORBELL;
    const bool reached = wait_for(&op[USBSTS], STS_ADVANCE, STS_ADVANCE, 20);
    op[USBSTS] = STS_ADVANCE;
    return reached;
}
