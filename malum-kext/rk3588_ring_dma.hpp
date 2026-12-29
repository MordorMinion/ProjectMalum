// SPDX-License-Identifier: MIT
//
// A ring in memory that one channel of a CoreLink DMA-330 reads for ever, into the FIFO of a peripheral.
//
// Sources: [R1] Rockchip RK3588 TRM Part 1 V1.0, [A] Arm DDI 0424D. The pages are those printed at the foot of the page.
// Q<n> is a point of QUESTIONS.md: the manuals leave it open.
#pragma once

#include <stdint.h>

namespace malum::ring_dma {

struct Ring {
    uint32_t channel;          /* of the controller, 0 to 7 */
    uint32_t request;          /* the peripheral's request line */
    uint32_t memory, bytes;    /* the ring; `bytes` is a multiple of 64, at most 2 MiB */
    uint32_t fifo;             /* the address that takes the words */
    volatile uint8_t *program; /* 256 bytes for the channel's program, not cached ... */
    uint32_t program_address;  /* ... and where the controller finds them */
};

namespace detail {

constexpr uint32_t burst_words =
    16; /* the longest burst: [R1] p. 1314; CCR's length field, [R1] pp. 1344-1345 */
constexpr uint32_t burst_bytes = burst_words * 4; /* what one request brings */
constexpr uint32_t most_bytes = 2u << 20; /* 128 x 256 bursts: two loop counters of 8 bits, [A] p. 4-10 */
constexpr uint32_t program_room = 256;
constexpr uint32_t patience_us = 1000; /* our choice, the manuals give no time */

/* Registers, offsets: [R1] pp. 1317-1320 */
constexpr uint32_t channel_state(uint32_t n) {
    return 0x100 + 8 * n;
} /* CSRn, [R1] p. 1318, bits p. 1336 */
constexpr uint32_t channel_pc(uint32_t n) {
    return 0x104 + 8 * n;
} /* CPCn, [R1] p. 1318, p. 1336 */
constexpr uint32_t channel_source(uint32_t n) {
    return 0x400 + 0x20 * n;
} /* SARn, [R1] pp. 1318-1319, p. 1343 */
constexpr uint32_t debug_status = 0xd00;    /* DBGSTATUS, [R1] p. 1361 */
constexpr uint32_t debug_command = 0xd04;   /* DBGCMD, [R1] p. 1361 */
constexpr uint32_t debug_bytes_0_1 = 0xd08; /* DBGINST0, [R1] p. 1361 */
constexpr uint32_t debug_bytes_2_5 = 0xd0c; /* DBGINST1, [R1] p. 1361 */

/* CSRn bits 3:0, [R1] p. 1336 */
enum State : uint32_t {
    stopped = 0x0,
    killing = 0x8,
    completing = 0x9,
    fault_completing = 0xe,
    faulting = 0xf
};

/* How both sides of a transfer look, CCRn: [R1] pp. 1343-1345, [A] pp. 3-26 to 3-28.
 *
 * Both sides move words of 32 bits, although the bus has 64 ([R1] p. 1364): the FIFO's address can lie in the upper half of
 * the bus while the ring's words lie in both, and [R1] p. 1369, table 12-3, allows offsets of 4 for 32 bits, not for 64.
 * The cache bits stay 0: no buffer on the way may answer for the FIFO, or the peripheral is told too early ([A] p. 2-19). */
constexpr uint32_t transfer_shape =
    1u << 0                   /* the source address counts up, [R1] p. 1345 */
    | 2u << 1                 /* 4 bytes a beat from the source, [R1] p. 1345 */
    | (burst_words - 1) << 4  /* beats of a source burst, [R1] p. 1345 */
    | 1u << 9                 /* ARPROT[1]: a non-secure channel must have it, [R1] p. 1344, [A] p. 3-27 */
    | 0u << 14                /* the FIFO's address stays, [R1] p. 1344 */
    | 2u << 15                /* 4 bytes a beat to the FIFO, [R1] p. 1344 */
    | (burst_words - 1) << 18 /* beats of a burst to the FIFO, [R1] p. 1344 */
    | 1u << 23;               /* AWPROT[1], as above, [R1] p. 1344, [A] p. 3-26 */

/* Puts the channel's instructions into memory, or only counts them if there is no memory. */
class Writer {
  public:
    explicit constexpr Writer(volatile uint8_t *to) : to_(to) {}
    constexpr uint32_t size() const { return size_; }

    enum Target : uint8_t { source = 0, shape = 1, destination = 2 }; /* rd: [A] p. 4-13 */
    constexpr void move(Target target, uint32_t value) {              /* DMAMOV, [A] p. 4-13 */
        byte(0xbc);
        byte(target);
        for (uint32_t shift = 0; shift < 32; shift += 8)
            byte(static_cast<uint8_t>(value >> shift));
    }
    constexpr void flush_requests(uint32_t line) { pair(0x35, line << 3); } /* DMAFLUSHP, [A] p. 4-6 */
    constexpr void wait_for_burst(uint32_t line) {
        pair(0x32, line << 3);
    } /* DMAWFP burst: bs 1, p 0, [A] p. 4-19 */
    constexpr void load() { byte(0x04); } /* DMALD, always: bs 0, x 0, [A] p. 4-8 */
    constexpr void store_and_tell(uint32_t line) { pair(0x2b, line << 3); } /* DMASTPB: bs 1, [A] p. 4-17 */
    constexpr void loop(uint32_t counter, uint32_t times) {
        pair(0x20 | counter << 1, times - 1);
    } /* DMALP, [A] pp. 4-10, 4-11 */
    /* DMALPEND, always: nf 1, bs 0, x 0. The jump is from here to the first instruction in the loop: [A] pp. 4-11, 4-12 */
    constexpr void loop_end(uint32_t counter, uint32_t begin) { pair(0x38 | counter << 2, size_ - begin); }
    /* The end of DMALPFE: nf 0, lc 1, [A] p. 4-12. It goes round until request_last is set, and DMAWFP burst clears that
     * ([A] p. 2-17), so it never ends. */
    constexpr void forever_end(uint32_t begin) { pair(0x2c, size_ - begin); }
    constexpr void end() { byte(0x00); } /* DMAEND, [A] p. 4-5 */

  private:
    constexpr void byte(uint8_t value) {
        if (to_) to_[size_] = value;
        ++size_;
    }
    constexpr void pair(uint32_t first, uint32_t second) {
        byte(static_cast<uint8_t>(first));
        byte(static_cast<uint8_t>(second));
    }
    volatile uint8_t *to_;
    uint32_t size_ = 0;
};

/* One burst for one request. DMAWFP burst lets nothing but a request for a burst through ([A] p. 4-19), so the FIFO has room
 * for all of it: the peripheral's level has to be set to match. Q1: the kind of request that a peripheral sends is not in [R1]. */
constexpr void write_burst(Writer &to, uint32_t line) {
    to.wait_for_burst(line);
    to.load();
    to.store_and_tell(line);
}

/* `count` bursts, 1 to 32768, with the two loop counters of a channel ([A] p. 4-11) */
constexpr void write_bursts(Writer &to, uint32_t line, uint32_t count) {
    if (const uint32_t blocks = count / 256) {
        to.loop(0, blocks);
        const uint32_t outer = to.size();
        to.loop(1, 256);
        const uint32_t inner = to.size();
        write_burst(to, line);
        to.loop_end(1, inner);
        to.loop_end(0, outer);
    }
    if (const uint32_t rest = count % 256) {
        to.loop(1, rest);
        const uint32_t inner = to.size();
        write_burst(to, line);
        to.loop_end(1, inner);
    }
}

struct Program {
    uint32_t prologue; /* bytes before the first burst */
    uint32_t size;
};

constexpr Program write_program(volatile uint8_t *memory, const Ring &ring, uint32_t first) {
    Writer to(memory);
    to.move(Writer::shape, transfer_shape); /* the order of the examples in [A] pp. 2-18, 2-20 */
    to.move(Writer::source, ring.memory + first);
    to.move(Writer::destination, ring.fifo);
    to.flush_requests(ring.request); /* forget what was asked for before, [A] pp. 2-18 to 2-20. Q2 */
    const uint32_t prologue = to.size();
    if (first) /* once from `first` to the end */
        write_bursts(to, ring.request, (ring.bytes - first) / burst_bytes);
    const uint32_t round = to.size(); /* DMALPFE stands here and is no instruction, [A] p. 4-13 */
    /* Between the end of the ring and its beginning stands only this. It leaves the byte lane alone, so the channel need not
     * even wait for its transfers: [A] p. 2-36. */
    to.move(Writer::source, ring.memory);
    write_bursts(to, ring.request, ring.bytes / burst_bytes);
    to.forever_end(round);
    to.end();
    return {prologue, to.size()};
}

/* The longest program: both ways through the ring with both kinds of loops */
static_assert(write_program(nullptr, Ring{7, 31, 0, most_bytes - burst_bytes, 0, nullptr, 0}, burst_bytes)
                  .size <= program_room);

/* What the processor wrote to memory has to be there before the controller is told to look. */
inline void memory_before_device() noexcept {
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

constexpr bool plausible(const Ring &ring) {
    return ring.channel < 8     /* [R1] p. 1314 */
           && ring.request < 32 /* 5 bits, [A] p. 4-19 */
           && ring.program && ring.bytes && ring.bytes <= most_bytes && ring.bytes % burst_bytes == 0 &&
           ring.memory % 4 == 0 &&
           ring.fifo % 4 == 0; /* a burst to a fixed address has to be aligned, [R1] p. 1368 */
}

template <class Registers> uint32_t state(Registers &dmac, uint32_t channel) noexcept {
    return dmac.rd32(channel_state(channel)) & 0xf; /* [R1] p. 1336 */
}

/* Has the controller execute one instruction: [R1] p. 1364, steps 3 to 6. It takes none while it is busy ([A] p. 2-13). */
template <class Registers, class Env>
bool execute(Registers &dmac, uint32_t bytes_0_1, uint32_t bytes_2_5, Env &env) noexcept {
    const auto idle = [&dmac] { return (dmac.rd32(debug_status) & 1) == 0; }; /* [R1] p. 1361 */
    if (!env.wait(patience_us, idle)) return false;
    dmac.wr32(debug_bytes_0_1, bytes_0_1);
    dmac.wr32(debug_bytes_2_5, bytes_2_5);
    dmac.wr32(debug_command, 0);        /* "execute", [R1] p. 1361 */
    return env.wait(patience_us, idle); /* it is done when it is idle again, [A] p. 2-14 */
}

} // namespace detail

/* Afterwards the channel reads nothing any more. False: it does not stop, and then its memory must not be used for anything
 * else. */
template <class Registers, class Env> bool stop(Registers &dmac, const Ring &ring, Env &env) noexcept {
    using namespace detail;
    if (ring.channel >= 8) return false;
    if (state(dmac, ring.channel) == stopped) return true;
    /* DMAKILL for the channel's own thread, also out of a fault: [A] pp. 2-28, 4-7, 4-8. The fields: [R1] p. 1361.
     * It waits for the transfers on the bus and throws away what the controller still holds ([A] p. 4-7). */
    constexpr uint32_t kill = 0x01u << 16 /* instruction byte 0 */ | 1u << 0 /* a channel's thread */;
    if (!execute(dmac, kill | ring.channel << 8, 0, env)) return false;
    return env.wait(patience_us, [&] { return state(dmac, ring.channel) == stopped; });
}

/* The channel reads the ring from byte `first` on (a multiple of 64) and does not stop. False: it did not start. The channel
 * has been stopped before. */
template <class Registers, class Env>
bool start(Registers &dmac, const Ring &ring, uint32_t first, Env &env) noexcept {
    using namespace detail;
    if (!plausible(ring) || first >= ring.bytes || first % burst_bytes) return false;
    /* DMAGO does nothing to a channel that is not stopped ([A] p. 4-6), and its program must not change under it */
    if (state(dmac, ring.channel) != stopped) return false;

    const Program program = write_program(ring.program, ring, first); /* [R1] p. 1364, steps 1 and 2 */
    memory_before_device();

    /* DMAGO, by the manager's thread (bit 0 is 0): byte 0 is 0xa0 with ns in bit 1, byte 1 the channel, then the address:
     * [A] pp. 4-6, 4-7; [R1] pp. 1361, 1364. The manager is non-secure and may start only non-secure channels: [R1] p. 1365. */
    constexpr uint32_t go_non_secure = 0xa2u << 16;
    if (!execute(dmac, go_non_secure | ring.channel << 24, ring.program_address, env)) {
        stop(dmac, ring, env);
        return false;
    }
    /* It runs when it has all its registers and stands at the first burst or later; before that `position` would see the
     * source address of the last time. */
    const bool runs = env.wait(patience_us, [&] {
        const uint32_t now = state(dmac, ring.channel);
        const uint32_t at = dmac.rd32(channel_pc(ring.channel)) - ring.program_address;
        return now != stopped && now < killing && at >= program.prologue && at < program.size;
    });
    if (!runs) stop(dmac, ring, env);
    return runs;
}

/* The byte of the ring that it reads next. False: it does not run, or has met a fault. */
template <class Registers> bool position(Registers &dmac, const Ring &ring, uint32_t &byte) noexcept {
    using namespace detail;
    if (ring.channel >= 8) return false;
    const uint32_t now = state(dmac, ring.channel);
    if (now == stopped || now >= killing) /* killing, completing, the two of a fault: [R1] p. 1336 */
        return false;
    /* The source address goes on with each load: [A] p. 4-8 */
    const uint32_t at = dmac.rd32(channel_source(ring.channel)) - ring.memory;
    if (at > ring.bytes) return false;
    byte = at == ring.bytes ? 0 : at; /* after the last load, until the next round sets the address again */
    return true;
}

} // namespace malum::ring_dma
