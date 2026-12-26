/* EHCI 1.0. Control and bulk pipes are in a ring that the controller goes round all the time (asynchronous), interrupt pipes in
 * lists that begin at a table of frames (periodic). A pipe is a queue head, a transfer up to four descriptors.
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
enum { STS_ADVANCE = 1u << 5, STS_HALTED = 1u << 12, STS_ALL = 0x3fu };

enum { LINK_END = 1u, LINK_QH = 2u };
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
    unlink_pipe(pipe);
    const uint32_t keep = toggle ? 0u : qh->overlay.token & QTD_TOGGLE;
    idle(qh);
    qh->overlay.token = keep;
}

static void update(struct hcd_pipe *pipe) {
    unlink_pipe(pipe);
    describe(pipe);
}

static uint32_t frame(struct hcd *hcd) {
    return hcd->op[FRINDEX] >> 3;
}

static const struct hcd_ops kOps = {open, close, start, stop, poll, clear, update, NULL, frame};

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
