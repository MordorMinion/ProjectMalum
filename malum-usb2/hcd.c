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
    if (config->max_packet == 0 || config->type == HCD_ISOCHRONOUS) return NULL;
    struct hcd_pipe *pipe = calloc(1, sizeof *pipe);
    if (!pipe) return NULL;
    pipe->hcd = hcd;
    pipe->config = *config;
    pipe->buffer_size = config->type == HCD_BULK ? 65536u : 4096u;
    pipe->buffer = hcd_alloc(hcd->memory, pipe->buffer_size);
    if (!pipe->buffer || !hcd->ops->open(pipe)) {
        hcd_free(hcd->memory, pipe->buffer, pipe->buffer_size);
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

uint32_t hcd_cancel(struct hcd_pipe *pipe) {
    if (!pipe->active) return 0;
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
