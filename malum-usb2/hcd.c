/* What both kinds of controllers have in common: memory, and transfers in pieces of a pipe's buffer.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "hcd.h"

#include <stdlib.h>
#include <string.h>

/* The memory may be mapped as a device's, where words have to be aligned and memcpy() does not care: these do on that side.
 * A buffer has room up to the next eight bytes. */
static void to_controller(uint8_t *to, const uint8_t *from, uint32_t size) {
    volatile uint64_t *word = (volatile uint64_t *)to;
    for (uint32_t i = 0; i < size; i += 8u) {
        uint64_t v = 0;
        memcpy(&v, from + i, size - i < 8u ? size - i : 8u);
        *word++ = v;
    }
}
static void from_controller(uint8_t *to, const uint8_t *from, uint32_t size) {
    const volatile uint64_t *word = (const volatile uint64_t *)from;
    for (uint32_t i = 0; i < size; i += 8u) {
        const uint64_t v = *word++;
        memcpy(to + i, &v, size - i < 8u ? size - i : 8u);
    }
}

bool hcd_memory_init(struct hcd_memory *memory, void *va, uint32_t pa, uint32_t size) {
    memset(memory, 0, sizeof *memory);
    if (pa % 4096u != 0u || size > sizeof memory->used * 8u * HCD_UNIT) return false;
    memory->va = va;
    memory->pa = pa;
    memory->size = size;
    return true;
}

void *hcd_alloc(struct hcd_memory *memory, uint32_t size) {
    const uint32_t units = (size + HCD_UNIT - 1u) / HCD_UNIT, all = memory->size / HCD_UNIT;
    uint32_t align = 1u;
    while (align < units && align < 4096u / HCD_UNIT)
        align *= 2u;
    for (uint32_t at = 0; at + units <= all; at += align) {
        uint32_t n = 0;
        while (n < units && !(memory->used[(at + n) / 32u] >> (at + n) % 32u & 1u))
            n++;
        if (n < units) continue;
        for (n = 0; n < units; n++)
            memory->used[(at + n) / 32u] |= 1u << (at + n) % 32u;
        volatile uint64_t *va = (volatile uint64_t *)(memory->va + at * HCD_UNIT);
        for (n = 0; n < units * HCD_UNIT / 8u; n++)
            va[n] = 0;
        return (void *)va;
    }
    return NULL;
}

void hcd_free(struct hcd_memory *memory, void *va, uint32_t size) {
    if (!va) return;
    const uint32_t at = (uint32_t)((uint8_t *)va - memory->va) / HCD_UNIT,
                   units = (size + HCD_UNIT - 1u) / HCD_UNIT;
    for (uint32_t n = 0; n < units; n++)
        memory->used[(at + n) / 32u] &= ~(1u << (at + n) % 32u);
}

/* Data comes in whole packets, so that a piece never ends within one. */
static uint32_t piece(const struct hcd_pipe *pipe) {
    const uint32_t left = pipe->length - pipe->done, packet = pipe->config.max_packet;
    const uint32_t most = pipe->buffer_size / packet * packet;
    return left < most ? left : most;
}

static void go_on(struct hcd_pipe *pipe) {
    pipe->chunk = piece(pipe);
    if (pipe->chunk && pipe->stage != HCD_IN)
        to_controller(pipe->buffer, pipe->data + pipe->done, pipe->chunk);
    pipe->hcd->ops->start(pipe, pipe->stage, pipe->chunk);
}

struct hcd_pipe *hcd_open(struct hcd *hcd, const struct hcd_config *config) {
    const bool timed = config->type == HCD_ISOCHRONOUS;
    if (config->max_packet == 0) return NULL;
    struct hcd_pipe *pipe = calloc(1, sizeof *pipe);
    if (!pipe) return NULL;
    pipe->hcd = hcd;
    pipe->config = *config;
    pipe->buffer_size = config->type == HCD_BULK ? 65536u : 4096u;
    if (timed) {
        const bool high = config->speed == HCD_HIGH;
        pipe->packet_bytes =
            (config->max_packet * (uint32_t)(high && config->mult ? config->mult : 1) + 7u) & ~7u;
        pipe->frame_bytes = (pipe->packet_bytes * (high ? 8u : 1u) + 4095u) & ~4095u;
        pipe->buffer_size = pipe->frame_bytes * HCD_FRAMES;
        pipe->packets = calloc(HCD_PACKETS, sizeof *pipe->packets);
        if (!pipe->packets) {
            free(pipe);
            return NULL;
        }
    }
    pipe->buffer = hcd_alloc(hcd->memory, pipe->buffer_size);
    if (!pipe->buffer || !hcd->ops->open(pipe)) {
        hcd_free(hcd->memory, pipe->buffer, pipe->buffer_size);
        free(pipe->packets);
        free(pipe);
        return NULL;
    }
    pipe->buffer_pa = hcd_pa(hcd->memory, pipe->buffer);
    pipe->next = hcd->pipes;
    hcd->pipes = pipe;
    return pipe;
}

void hcd_close(struct hcd_pipe *pipe) {
    if (!pipe) return;
    struct hcd *hcd = pipe->hcd;
    (void)hcd_cancel(pipe);
    hcd->ops->close(pipe);
    for (struct hcd_pipe **p = &hcd->pipes; *p; p = &(*p)->next)
        if (*p == pipe) {
            *p = pipe->next;
            break;
        }
    hcd_free(hcd->memory, pipe->buffer, pipe->buffer_size);
    free(pipe->packets);
    free(pipe);
}

void hcd_submit(struct hcd_pipe *pipe, enum hcd_stage stage, void *data, uint32_t length, hcd_done call,
                void *context) {
    pipe->active = true;
    pipe->stage = stage;
    pipe->data = data;
    pipe->length = length;
    pipe->done = 0;
    pipe->call = call;
    pipe->context = context;
    go_on(pipe);
}

uint32_t hcd_packet_interval(const struct hcd_pipe *pipe) {
    const uint8_t n = pipe->config.interval;
    return 1u << (n == 0 ? 0 : n > 16 ? 15 : n - 1);
}

bool hcd_packet(struct hcd_pipe *pipe, uint64_t frame, uint8_t part, void *data, uint32_t length,
                hcd_done call, void *context) {
    const uint64_t now = hcd_frame(pipe->hcd);
    if (pipe->count == HCD_PACKETS || frame > now + HCD_FRAMES - 2u) return false;
    struct hcd_packet *p = &pipe->packets[(pipe->oldest + pipe->count) % HCD_PACKETS];
    *p = (struct hcd_packet){.data = data,
                             .length = length < pipe->packet_bytes ? length : pipe->packet_bytes,
                             .frame = frame,
                             .part = part,
                             .late = frame <= now, /* the controller may have read the present frame's list */
                             .call = call,
                             .context = context};
    pipe->count++;
    pipe->active = true;
    if (p->late) return true;
    if (!pipe->config.in) to_controller(pipe->buffer + hcd_packet_offset(pipe, p), data, p->length);
    pipe->hcd->ops->packet(pipe, p);
    return true;
}

static void poll_packets(struct hcd_pipe *pipe) {
    /* a packet's end makes the program queue another one, which can be late already: not for ever */
    for (unsigned n = 0; pipe->count && n < 2u * HCD_PACKETS; n++) {
        const struct hcd_packet p = pipe->packets[pipe->oldest];
        enum hcd_status status = HCD_MISSED;
        uint32_t length = 0;
        if (!p.late && !pipe->hcd->ops->packet_over(pipe, &p, &status, &length)) return;
        if (length > p.length) length = p.length;
        if (pipe->config.in && length)
            from_controller(p.data, pipe->buffer + hcd_packet_offset(pipe, &p), length);
        pipe->oldest = (pipe->oldest + 1u) % HCD_PACKETS;
        pipe->active = --pipe->count != 0;
        p.call(p.context, status, length);
    }
}

uint32_t hcd_cancel(struct hcd_pipe *pipe) {
    if (!pipe->active) return 0;
    if (pipe->packets) {
        pipe->hcd->ops->packets_stop(pipe);
        pipe->count = pipe->oldest = 0;
        pipe->active = false;
        return 0;
    }
    const uint32_t part = pipe->hcd->ops->stop(pipe);
    if (part && pipe->stage == HCD_IN) from_controller(pipe->data + pipe->done, pipe->buffer, part);
    pipe->active = false;
    return pipe->done + part;
}

void hcd_clear(struct hcd_pipe *pipe, bool toggle) {
    pipe->hcd->ops->clear(pipe, toggle);
}

void hcd_update(struct hcd_pipe *pipe, const struct hcd_config *config) {
    pipe->config.max_packet = config->max_packet;
    pipe->config.mult = config->mult;
    pipe->hcd->ops->update(pipe);
}

unsigned hcd_poll(struct hcd *hcd) {
    unsigned active = 0;
    if (hcd->ops->finish) hcd->ops->finish(hcd);
    for (struct hcd_pipe *pipe = hcd->pipes, *next; pipe; pipe = next) {
        next = pipe->next;
        if (!pipe->active) continue;
        enum hcd_status status = HCD_OK;
        uint32_t length = 0;
        active++;
        if (pipe->packets) {
            poll_packets(pipe);
            continue;
        }
        if (!hcd->ops->poll(pipe, &status, &length)) continue;
        if (length > pipe->chunk) length = pipe->chunk;
        if (length && pipe->stage == HCD_IN) from_controller(pipe->data + pipe->done, pipe->buffer, length);
        pipe->done += length;
        if (status == HCD_OK && length == pipe->chunk && pipe->done < pipe->length) {
            go_on(pipe);
            continue;
        }
        pipe->active = false;
        pipe->call(pipe->context, status, pipe->done); /* it may submit again, but not close a pipe */
    }
    return active;
}

void hcd_place(struct hcd *hcd, struct hcd_pipe *pipe, uint32_t frames) {
    uint32_t level = 0;
    while (level < 5u && 2u << level <= frames)
        level++;
    uint32_t best = 0, least = ~0u;
    for (uint32_t phase = 0; phase < 1u << level; phase++) {
        uint32_t load = 0;
        for (uint32_t f = phase; f < 32u; f += 1u << level)
            if (hcd->load[f] > load) load = hcd->load[f];
        if (load < least) best = phase, least = load;
    }
    pipe->level = level;
    pipe->phase = best;
}

uint64_t hcd_frame(struct hcd *hcd) {
    const uint64_t now = hcd->ops->frame(hcd) & 0x7ffu;
    hcd->frame += (now - hcd->frame) & 0x7ffu;
    return hcd->frame;
}

uint64_t hcd_eighth(struct hcd *hcd) {
    if (!hcd->ops->eighth) return hcd_frame(hcd) * 8u;
    const uint32_t now = hcd->ops->eighth(hcd); /* read once: it goes on */
    hcd->frame += (now / 8u - hcd->frame) & 0x7ffu;
    return hcd->frame * 8u + now % 8u;
}

unsigned hcd_events(struct hcd *hcd) {
    return hcd->ops->events(hcd);
}
void hcd_interrupts(struct hcd *hcd, bool on) {
    hcd->ops->interrupts(hcd, on);
}
void hcd_interrupt_test(struct hcd *hcd, bool begin) {
    hcd->ops->interrupt_test(hcd, begin);
}
