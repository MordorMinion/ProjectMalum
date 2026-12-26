/* Isochronous transfers at EHCI, which no device of QEMU makes: against a model of the controller's part that does them, after
 * EHCI 1.0, 4.7 and 4.12. Its time goes on while the driver waits. The device behind it keeps what it gets, and sends what
 * can be told from its place in time.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hcd.h"

enum { POOL = 4 << 20, POOL_PA = 0x10000000 };
static uint8_t *pool;
static uint32_t registers[64];
static uint32_t *const op = registers + 4;
static struct hcd hcd;
static struct hcd_memory memory;
static int failed;

static void check(bool ok, const char *what) {
    if (!ok) printf("FAIL %s\n", what), failed = 1;
}
static void *at(uint32_t pa) {
    if (pa < POOL_PA || pa >= POOL_PA + POOL) printf("FAIL the controller reads at 0x%x\n", pa), exit(1);
    return pool + (pa - POOL_PA);
}
static uint8_t pattern(uint32_t frame, uint32_t part, uint32_t i) {
    return (uint8_t)(frame * 7u + part * 31u + i * 3u + (i >> 8));
}
static uint32_t in_size = 1000; /* what the device sends */
static uint32_t hub_late;       /* by how many eighths, as others were first on its slower side */

/* ---- the device ---- */
static struct {
    uint32_t frame, part, size, sum_ok, address;
} log_[20000];
static unsigned logged;
static uint8_t partial[1100];
static uint32_t partial_size;
static void got(uint32_t address, uint32_t frame, uint32_t part, const uint8_t *data, uint32_t size) {
    uint32_t ok = 1;
    for (uint32_t i = 0; i < size; i++)
        ok &= data[i] == pattern(frame, part, i);
    if (logged < 20000) log_[logged++] = (__typeof__(log_[0])){frame, part, size, ok, address};
}

/* ---- the controller: an eighth of a frame ---- */
static bool skip_frame; /* it is busy elsewhere and does not come to its lists */
static void eighth(void) {
    const uint32_t index = op[3], frame = index >> 3 & 1023u, part = index & 7u;
    op[3] = (index + 1u) & 0x3fffu;
    if (!(op[0] & 0x10u) || skip_frame) return;
    uint32_t link = ((uint32_t *)at(op[5]))[frame];
    for (unsigned n = 0; !(link & 1u); n++) {
        if (n > 200) printf("FAIL a list has no end\n"), exit(1);
        uint32_t *d = at(link & ~31u);
        const uint32_t kind = link >> 1 & 3u;
        link = d[0];
        if (kind == 1) break; /* the queue heads come last */
        if (kind == 0) {
            uint32_t *t = &d[1 + part];
            if (!(*t >> 31)) continue;
            const bool in = d[10] >> 11 & 1u;
            const uint32_t most = (d[10] & 0x7ffu) * (d[11] & 3u), page = *t >> 12 & 7u, offset = *t & 0xfffu;
            uint32_t size = *t >> 16 & 0xfffu;
            static uint8_t data[3072 + 8];
            check(size <= most, "a packet is not longer than the endpoint takes");
            if (in) {
                if (in_size < size) size = in_size;
                for (uint32_t i = 0; i < size; i++)
                    data[i] = pattern(index >> 3, part, i);
            }
            for (uint32_t i = 0; i < size; i++) { /* over the end of a page it goes on in the next */
                const uint32_t p = page + (offset + i) / 4096u;
                uint8_t *b = at((d[9 + p] & ~0xfffu) + (offset + i) % 4096u);
                if (in)
                    *b = data[i];
                else
                    data[i] = *b;
            }
            if (!in) got(d[9] & 0x7fu, index >> 3, part, data, size);
            *t = (*t & 0xf000ffffu & ~(1u << 31)) | size << 16;
        } else {
            uint32_t *state = &d[3];
            const bool in = d[1] >> 31;
            if (!(*state & 0x80u)) continue;
            const uint32_t left = *state >> 16 & 0x3ffu;
            check((d[1] >> 16 & 0x7fu) == 5 && (d[1] >> 24 & 0x7fu) == 3,
                  "split: the hub's address and port");
            if (!in && d[2] >> part & 1u) {
                const uint32_t size = left < 188 ? left : 188, count = d[5] & 7u, position = d[5] >> 3 & 3u;
                check(count != 0, "split: counts its parts");
                check(position == (partial_size == 0 ? (count > 1 ? 1u : 0u)
                                   : count > 1       ? 2u
                                                     : 3u),
                      "split: first, middle, last");
                for (uint32_t i = 0; i < size; i++) {
                    const uint32_t offset = (d[4] & 0xfffu) + partial_size + i;
                    partial[partial_size + i] =
                        *(uint8_t *)at(((offset < 4096 ? d[4] : d[5]) & ~0xfffu) + offset % 4096u);
                }
                partial_size += size;
                const uint32_t next = count == 2 ? 3u : 2u;
                d[5] = (d[5] & ~0x1fu) | (count - 1u) | (count > 1 ? next << 3 : 0u);
                *state = (*state & ~0x3ff0000u) | (left - size) << 16;
                if (count == 1) {
                    got(d[1] & 0x7fu, index >> 3, 0, partial, partial_size);
                    partial_size = 0;
                    *state &= ~0x80u;
                }
            }
            if (in && d[2] & 1u << part && part == 0) *state |= 2u; /* asked */
            if (in && d[2] >> 8 >> part & 1u && *state & 2u && part >= 2u + hub_late) {
                /* the hub hands on what came in the eighth before */
                static uint32_t given;
                if (part == 2u + hub_late) given = 0;
                uint32_t size = in_size - given < 188 ? in_size - given : 188;
                const uint32_t total = given + left;
                check(total >= in_size, "split: room for all of it");
                for (uint32_t i = 0; i < size; i++) {
                    const uint32_t offset = (d[4] & 0xfffu) + given + i;
                    *(uint8_t *)at(((offset < 4096 ? d[4] : d[5]) & ~0xfffu) + offset % 4096u) =
                        pattern(index >> 3, 0, given + i);
                }
                given += size;
                *state = (*state & ~0x3ff0000u) | (left - size) << 16;
                if (given == in_size) *state &= ~0x82u;
            }
        }
    }
}

void hcd_delay_us(uint32_t us) {
    static uint32_t rest;
    if (op[0] & 2u) op[0] &= ~2u, op[3] = 0;
    op[1] = (op[0] & 1u ? 0u : 1u << 12) | (op[0] & 0x40u ? 0x20u : 0u);
    op[0] &= ~0x40u;
    for (rest += us; rest >= 125u; rest -= 125u)
        if (op[0] & 1u) eighth();
}

/* ---- the tests ---- */
static unsigned good, missed, bad;
static uint32_t lengths;
static void over(void *context, enum hcd_status status, uint32_t length) {
    good += status == HCD_OK, missed += status == HCD_MISSED, bad += status != HCD_OK && status != HCD_MISSED;
    lengths += length;
    if (context && status == HCD_OK) *(uint32_t *)context = length;
}

static void run(const char *name, struct hcd_config c, uint32_t length, unsigned packets) {
    static uint8_t data[HCD_PACKETS * 2][3072];
    static uint32_t frames[HCD_PACKETS * 2], parts[HCD_PACKETS * 2], came[HCD_PACKETS * 2];
    struct hcd_pipe *pipe = hcd_open(&hcd, &c);
    char what[96];
    check(pipe != NULL, name);
    if (!pipe) return;
    const bool high = c.speed == HCD_HIGH;
    const uint32_t step = hcd_packet_interval(pipe);
    uint64_t when = (hcd_frame(&hcd) + 3) * (high ? 8 : 1);
    unsigned sent = 0, wrong = 0, seen = 0;
    good = missed = bad = logged = lengths = 0;
    while (good + missed + bad < packets) {
        while (sent < packets) {
            const unsigned k = sent % (HCD_PACKETS * 2);
            const uint32_t frame = (uint32_t)(high ? when / 8 : when), part = high ? (uint32_t)(when % 8) : 0;
            if (sent - (good + missed + bad) >= HCD_PACKETS) break;
            if (!c.in)
                for (uint32_t i = 0; i < length; i++)
                    data[k][i] = pattern(frame, part, i);
            else
                memset(data[k], 0xee, length), came[k] = 0;
            frames[k] = frame, parts[k] = part;
            if (!hcd_packet(pipe, frame, (uint8_t)part, data[k], length, over, &came[k])) break;
            when += step, sent++;
        }
        hcd_delay_us(1000);
        hcd_poll(&hcd);
        /* the packets that came in, before their places are used again */
        for (; c.in && seen < good + missed + bad; seen++) {
            const unsigned k = seen % (HCD_PACKETS * 2);
            wrong += came[k] != in_size;
            for (uint32_t i = 0; i < came[k]; i++)
                wrong += data[k][i] != pattern(frames[k], parts[k], i);
        }
    }
    snprintf(what, sizeof what, "%s: %u good, %u missed, %u bad of %u", name, good, missed, bad, packets);
    check(good == packets, what);
    if (!c.in) {
        snprintf(what, sizeof what, "%s: the device got %u of %u", name, logged, packets);
        check(logged == packets, what);
        for (unsigned i = 0; i < logged; i++)
            wrong += !log_[i].sum_ok || log_[i].size != length || log_[i].address != c.address;
    }
    snprintf(what, sizeof what, "%s: %u wrong bytes or packets", name, wrong);
    check(!wrong, what);

    /* some that the controller does not come to, some too late, some that are taken back */
    const uint64_t now = hcd_frame(&hcd);
    good = missed = bad = 0;
    skip_frame = true;
    for (unsigned i = 0; i < 4; i++)
        check(hcd_packet(pipe, now + 2 + i, 0, data[i], length, over, NULL), "missed: queued");
    for (unsigned t = 0; t < 12; t++)
        hcd_delay_us(1000), hcd_poll(&hcd);
    skip_frame = false;
    snprintf(what, sizeof what, "%s: %u of 4 missed", name, missed);
    check(missed == 4, what);
    check(hcd_packet(pipe, now, 0, data[0], length, over, NULL), "late: taken");
    hcd_poll(&hcd);
    check(missed == 5, "late: missed");
    check(!hcd_packet(pipe, hcd_frame(&hcd) + HCD_FRAMES, 0, data[0], length, over, NULL),
          "too early: refused");
    for (unsigned i = 0; i < 4; i++)
        hcd_packet(pipe, hcd_frame(&hcd) + 3 + i, 0, data[i], length, over, NULL);
    (void)hcd_cancel(pipe);
    for (unsigned t = 0; t < 12; t++)
        hcd_delay_us(1000), hcd_poll(&hcd);
    check(good == 0 && missed == 5 && bad == 0, "taken back: no more of them");
    hcd_close(pipe);
}

int main(void) {
    pool = aligned_alloc(4096, POOL);
    memset(pool, 0xa5, POOL);
    registers[0] = 0x01000010; /* the operational registers begin at 0x10 */
    check(hcd_memory_init(&memory, pool, POOL_PA, POOL) &&
              ehci_start(&hcd, (volatile uint8_t *)registers, &memory),
          "starts");
    unsigned before = 0, after = 0;
    for (unsigned i = 0; i < 1024; i++)
        before += (unsigned)__builtin_popcount(memory.used[i]);
    const struct hcd_config high = {.address = 9,
                                    .endpoint = 1,
                                    .type = HCD_ISOCHRONOUS,
                                    .speed = HCD_HIGH,
                                    .max_packet = 1024,
                                    .mult = 1,
                                    .interval = 1};
    const struct hcd_config full = {.address = 7,
                                    .endpoint = 2,
                                    .type = HCD_ISOCHRONOUS,
                                    .speed = HCD_FULL,
                                    .max_packet = 1023,
                                    .mult = 1,
                                    .interval = 1,
                                    .hub = 5,
                                    .hub_port = 3};
    struct hcd_config c = high;
    run("out, each eighth", c, 1024, 3000);
    c.mult = 3;
    run("out, three packets in each eighth", c, 3072, 1500);
    c.interval = 4;
    run("out, each frame", c, 777, 400);
    c = high, c.in = true, c.interval = 2;
    run("in, each other eighth", c, 1024, 3000);
    c.mult = 3, c.interval = 1, in_size = 2900;
    run("in, three packets in each eighth", c, 3072, 1500);
    c = full;
    run("split out, small", c, 100, 2500);
    run("split out, 192", c, 192, 300);
    run("split out, large", c, 1023, 300);
    c.in = true, in_size = 180;
    run("split in, small", c, 1023, 300);
    in_size = 1000;
    run("split in, large", c, 1023, 300);
    c.max_packet = 192, in_size = 192, hub_late = 2;
    run("split in, late", c, 192, 300);
    hub_late = 0;
    for (unsigned i = 0; i < 1024; i++)
        after += (unsigned)__builtin_popcount(memory.used[i]);
    check(before == after, "all memory is given back");
    /* two at once, in the same frames */
    c = high, c.interval = 4;
    struct hcd_pipe *one = hcd_open(&hcd, &c), *two = hcd_open(&hcd, &full);
    static uint8_t data[1024];
    good = missed = bad = logged = 0;
    const uint64_t now = hcd_frame(&hcd);
    for (unsigned i = 0; i < 20; i++) {
        hcd_packet(one, now + 3 + i, 0, data, 500, over, NULL);
        hcd_packet(two, now + 3 + i, 0, data, 500, over, NULL);
    }
    for (unsigned t = 0; t < 40; t++)
        hcd_delay_us(1000), hcd_poll(&hcd);
    check(good == 40 && logged == 40, "two pipes in the same frames");
    hcd_close(one);
    hcd_close(two);
    if (!failed) puts("ok");
    return failed;
}
