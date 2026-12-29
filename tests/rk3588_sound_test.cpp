// SPDX-License-Identifier: MIT
//
// The three sound headers against models that are made from the manuals: [R1], [R2] Rockchip RK3588 TRM Part 1 and 2, [A] Arm
// DDI 0424D. The models know nothing of the headers' constants: their offsets and codes are written out here a second time.
#include "rk3588_hdmi_sound.hpp"
#include "rk3588_i2s_out.hpp"
#include "rk3588_ring_dma.hpp"

#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace {

int checks = 0, failures = 0;

void check(bool good, const std::string &what) {
    ++checks;
    if (!good) {
        ++failures;
        std::printf("FAILED: %s\n", what.c_str());
    }
}

struct Device {
    virtual ~Device() = default;
    virtual uint32_t read(uint32_t offset) = 0;
    virtual void write(uint32_t offset, uint32_t value) = 0;
};

/* What the headers see */
struct Port {
    Device *device;
    uint32_t rd32(uint32_t offset) { return device->read(offset); }
    void wr32(uint32_t offset, uint32_t value) { device->write(offset, value); }
};

/* Time goes on only here. */
struct Clock {
    std::function<void()> microsecond = [] {};
    uint64_t now = 0;
    void tick() {
        ++now;
        microsecond();
    }
    template <class F> bool wait(uint32_t us, F done) {
        for (uint32_t i = 0; i < us; ++i) {
            if (done()) return true;
            tick();
        }
        return done();
    }
    void delay(uint32_t us) {
        for (uint32_t i = 0; i < us; ++i)
            tick();
    }
};

/* ---- The DMA controller, [A] and [R1] section 12 ---- */

struct Dma330 : Device {
    static constexpr uint32_t program_at = 0x7ff00000, fifo_at = 0xfddf0024;
    uint8_t program[256];
    uint32_t program_bytes_seen = 0; /* the highest byte that was fetched, plus one */

    /* The peripheral: it asks for a burst when asked to, and counts what comes */
    uint32_t line = 2;
    std::function<bool()> wants_burst = [] { return true; };
    std::function<void(uint32_t)> takes = [](uint32_t) {}; /* the address in memory that a word came from */
    bool request_seen = false;
    uint32_t bursts_without_request = 0, acknowledged = 0, bursts = 0;

    struct Channel {
        uint32_t state = 0, pc = 0, sar = 0, dar = 0, ccr = 0, lc[2] = {0, 0};
        bool non_secure = false, type_is_burst = false, last = false, flushed = false;
        std::deque<uint32_t> fifo;
    } channel[8];

    bool manager_fault = false, busy_for_ever = false, kill_hangs = false;
    uint32_t inst0 = 0, inst1 = 0, commands = 0, bad_access = 0;
    uint32_t busy_left = 0;
    std::string trouble;

    Dma330() { std::memset(program, 0xff, sizeof program); }

    uint32_t read(uint32_t o) override {
        if (o >= 0x100 && o < 0x140) {
            Channel &c = channel[(o - 0x100) / 8];
            return o & 4 ? c.pc : c.state | uint32_t{c.non_secure} << 21;
        }
        if (o >= 0x400 && o < 0x500) {
            Channel &c = channel[(o - 0x400) / 0x20];
            switch (o & 0x1f) {
            case 0x00:
                return c.sar;
            case 0x04:
                return c.dar;
            case 0x08:
                return c.ccr;
            case 0x0c:
                return c.lc[0];
            case 0x10:
                return c.lc[1];
            }
        }
        if (o == 0xd00) return busy_for_ever || busy_left;
        if (o == 0x30) return manager_fault;
        ++bad_access; /* DBGCMD, DBGINST0 and 1 too, which are WO: [R1] p. 1361 */
        return 0;
    }
    void write(uint32_t o, uint32_t v) override {
        if (busy_for_ever || busy_left) trouble = "a write to the debug registers while they are busy";
        if (o == 0xd08)
            inst0 = v;
        else if (o == 0xd0c)
            inst1 = v;
        else if (o == 0xd04 && v == 0)
            command();
        else
            ++bad_access;
    }
    void command() {
        ++commands;
        busy_left = 2;
        const uint32_t b0 = inst0 >> 16 & 0xff, b1 = inst0 >> 24;
        Channel &c = channel[inst0 >> 8 & 7];
        if (inst0 & 1) { /* a channel's thread */
            if (b0 != 0x01) {
                trouble = "something else than DMAKILL for a channel";
                return;
            }
            if (kill_hangs) {
                c.state = 8;
                return;
            }
            c = Channel{0, c.pc, c.sar, c.dar, c.ccr, {c.lc[0], c.lc[1]}, false, false, false, false, {}};
        } else if ((b0 & 0xfd) == 0xa0 && (b1 & 0xf8) == 0) { /* DMAGO, [A] p. 4-6 */
            if (!(b0 & 2)) {
                manager_fault = true; /* a secure channel from a non-secure manager */
                return;
            }
            Channel &g = channel[b1];
            if (g.state != 0) return; /* DMANOP */
            g.state = 1;
            g.non_secure = true;
            g.pc = inst1;
        } else {
            trouble = "an instruction that the manager must not get";
        }
    }

    void fault(Channel &c, const char *why) {
        c.state = 0xf;
        c.fifo.clear();
        trouble = why;
    }
    uint32_t fetch(uint32_t at) {
        const uint32_t i = at - program_at;
        if (i >= sizeof program) {
            trouble = "it left its program";
            return 0xff;
        }
        if (i + 1 > program_bytes_seen) program_bytes_seen = i + 1;
        return program[i];
    }
    void acknowledge() {
        ++acknowledged;
        request_seen = false;
    }

    void step(Channel &c) {
        if (c.state == 7) { /* waiting for the peripheral */
            if (!wants_burst()) return;
            c.state = 1;
            c.type_is_burst = true;
            c.last = false;
            request_seen = true;
            c.pc += 2;
            return;
        }
        if (c.state != 1) return;
        const uint32_t op = fetch(c.pc);
        const bool conditional = op & 1, for_burst = op & 2;
        if ((op & 0xfc) == 0x04) { /* DMALD, [A] p. 4-8 */
            if (!conditional || for_burst == c.type_is_burst) load(c, conditional && !for_burst);
            c.pc += 1;
        } else if (op == 0xbc) { /* DMAMOV, [A] p. 4-13 */
            const uint32_t to = fetch(c.pc + 1);
            uint32_t value = 0;
            for (uint32_t i = 0; i < 4; ++i)
                value |= fetch(c.pc + 2 + i) << 8 * i;
            if (to == 0)
                c.sar = value;
            else if (to == 2)
                c.dar = value;
            else if (to == 1) {
                if (!(value >> 9 & 1) || !(value >> 23 & 1))
                    return fault(c, "a secure access by a non-secure channel");
                c.ccr = value;
            } else
                return fault(c, "DMAMOV to nowhere");
            c.pc += 6;
        } else if (op == 0x35) { /* DMAFLUSHP, [A] p. 4-6 */
            if (fetch(c.pc + 1) != line << 3) return fault(c, "another peripheral");
            c.flushed = true;
            c.pc += 2;
        } else if ((op & 0xfc) == 0x30) { /* DMAWFP, [A] p. 4-19 */
            if (fetch(c.pc + 1) != line << 3) return fault(c, "another peripheral");
            if (op != 0x32) return fault(c, "this peripheral sends bursts only");
            if (request_seen) return fault(c, "the last request has no answer");
            c.state = 7;
        } else if ((op & 0xfd) == 0x29) { /* DMASTP, [A] p. 4-17 */
            if (fetch(c.pc + 1) != line << 3) return fault(c, "another peripheral");
            if (for_burst == c.type_is_burst) {
                store(c);
                acknowledge();
            }
            c.pc += 2;
        } else if ((op & 0xfd) == 0x20) { /* DMALP, [A] p. 4-10 */
            c.lc[op >> 1 & 1] = fetch(c.pc + 1);
            c.pc += 2;
        } else if ((op & 0xe8) == 0x28 && !conditional) { /* DMALPEND, [A] p. 4-11 */
            uint32_t &counter = c.lc[op >> 2 & 1];
            const uint32_t back = fetch(c.pc + 1);
            bool again = !c.last;
            if (op & 0x10) {
                again = counter != 0;
                if (again) --counter;
            } else if (!(op & 4))
                return fault(c, "lc has to be 1 at the end of DMALPFE");
            c.pc = again ? c.pc - back : c.pc + 2;
        } else if (op == 0x00) { /* DMAEND */
            c.state = 0;
        } else
            fault(c, "an instruction that is not in the book");
    }
    void load(Channel &c, bool single) {
        const uint32_t size = 1u << (c.ccr >> 1 & 7), beats = single ? 1 : (c.ccr >> 4 & 15) + 1;
        if (size != 4 || !(c.ccr & 1)) return fault(c, "the ring is not read as words, one after the other");
        for (uint32_t i = 0; i < beats; ++i, c.sar += size)
            c.fifo.push_back(c.sar);
        if (c.fifo.size() > 256) /* 128 lines of 8 bytes: [R1] p. 1363 */
            fault(c, "the controller's own FIFO is too small");
    }
    void store(Channel &c) {
        const uint32_t size = 1u << (c.ccr >> 15 & 7), beats = (c.ccr >> 18 & 15) + 1;
        if (size != 4 || (c.ccr >> 14 & 1) || c.dar != fifo_at)
            return fault(c, "not to the FIFO's one address, word by word");
        if (c.fifo.size() < beats) return fault(c, "a store without its load");
        if (!request_seen) ++bursts_without_request;
        ++bursts;
        for (uint32_t i = 0; i < beats; ++i) {
            takes(c.fifo.front());
            c.fifo.pop_front();
        }
    }
    void run(uint32_t instructions) {
        if (busy_left) --busy_left;
        for (uint32_t i = 0; i < instructions; ++i)
            for (Channel &c : channel)
                step(c);
    }
};

using malum::ring_dma::Ring;

Ring ring_for(Dma330 &dma, uint32_t channel, uint32_t memory, uint32_t bytes) {
    return {channel, dma.line, memory, bytes, Dma330::fifo_at, dma.program, Dma330::program_at};
}

void test_rounds(uint32_t channel, uint32_t bytes, uint32_t first) {
    const std::string name = "ring of " + std::to_string(bytes) + " from " + std::to_string(first) + ": ";
    Dma330 dma;
    Clock env;
    env.microsecond = [&] { dma.run(4); };
    Port port{&dma};
    const Ring ring = ring_for(dma, channel, 0x30000040, bytes);
    uint64_t words = 0, wrong = 0;
    dma.takes = [&](uint32_t from) {
        wrong += from != ring.memory + (first + words * 4) % bytes;
        ++words;
    };
    check(malum::ring_dma::start(port, ring, first, env), name + "it starts");
    uint64_t bad_position = 0;
    const uint64_t enough = 3ull * bytes / 4 + 32; /* three rounds, and over the seam once more */
    uint64_t patience = 4 * enough + 1000;
    while (words < enough && dma.trouble.empty() && patience--) {
        dma.run(1);
        uint32_t byte = ~0u;
        const uint64_t in_flight = dma.channel[channel].fifo.size() * 4;
        const bool good = malum::ring_dma::position(port, ring, byte);
        bad_position += !good || byte != (first + words * 4 + in_flight) % bytes;
    }
    check(dma.trouble.empty(), name + "no trouble, but: " + dma.trouble);
    check(words >= enough && wrong == 0, name + "each word, in order, for three rounds");
    check(bad_position == 0, name + "the position");
    check(dma.bursts_without_request == 0 && dma.bursts - dma.acknowledged <= 1,
          name + "one request for each burst");
    check(dma.channel[channel].flushed, name + "old requests are forgotten");
    check(dma.program_bytes_seen <= 256, name + "the program has room");
    check(malum::ring_dma::stop(port, ring, env), name + "it stops");
    const uint64_t then = words;
    dma.run(1000);
    uint32_t byte;
    check(words == then && !malum::ring_dma::position(port, ring, byte), name + "nothing is read any more");
    check(dma.bad_access == 0, name + "no other registers");
}

void test_ring_dma() {
    test_rounds(0, 64, 0);
    test_rounds(1, 128, 64);
    test_rounds(2, 4096, 0);
    test_rounds(3, 4096, 4032);
    test_rounds(4, 16384 - 64, 640); /* 255 bursts */
    test_rounds(5, 16384, 64);       /* 256 */
    test_rounds(6, 16384 + 64, 128); /* 257 */
    test_rounds(7, 65536 + 192, 16384 + 64);
    test_rounds(0, 2u << 20, 0);
    test_rounds(0, 2u << 20, 64);
    test_rounds(5, (2u << 20) - 64, 1u << 20);

    { /* without a request nothing moves */
        Dma330 dma;
        Clock env;
        env.microsecond = [&] { dma.run(4); };
        Port port{&dma};
        bool wants = false;
        dma.wants_burst = [&] { return wants; };
        const Ring ring = ring_for(dma, 0, 0x1000, 1024);
        check(malum::ring_dma::start(port, ring, 256, env), "it starts while the peripheral is quiet");
        dma.run(1000);
        uint32_t byte = 0;
        check(dma.bursts == 0 && dma.channel[0].fifo.empty(), "nothing is sent without a request");
        check(malum::ring_dma::position(port, ring, byte) && byte == 256, "and it stands at its first byte");
        const uint32_t commands = dma.commands;
        check(!malum::ring_dma::start(port, ring, 0, env) && dma.commands == commands,
              "no second start while it runs");
        wants = true;
        dma.run(200);
        check(dma.bursts > 5 && dma.trouble.empty(), "it goes on when it is asked");
        check(malum::ring_dma::stop(port, ring, env), "stopped in the middle");
        std::vector<uint32_t> from;
        dma.takes = [&](uint32_t a) { from.push_back(a); };
        dma.request_seen = false;
        check(malum::ring_dma::start(port, ring, 512, env), "and started again");
        dma.run(20);
        check(!from.empty() && from[0] == 0x1000 + 512, "at the new place");

        /* a fault */
        dma.fault(dma.channel[0], "");
        check(!malum::ring_dma::position(port, ring, byte), "no position after a fault");
        check(malum::ring_dma::stop(port, ring, env) && dma.channel[0].state == 0,
              "stop gets it out of the fault");
        dma.request_seen = false;
        dma.trouble.clear();
        check(malum::ring_dma::start(port, ring, 0, env) && malum::ring_dma::position(port, ring, byte),
              "it runs again");
        dma.channel[0].state = 0xe;
        check(!malum::ring_dma::position(port, ring, byte), "nor while a fault completes");
        dma.kill_hangs = true;
        check(!malum::ring_dma::stop(port, ring, env), "a channel that does not stop is reported");
    }
    { /* a controller that is always busy */
        Dma330 dma;
        Clock env;
        Port port{&dma};
        const Ring ring = ring_for(dma, 0, 0x1000, 1024);
        dma.busy_for_ever = true;
        check(!malum::ring_dma::start(port, ring, 0, env), "never idle: it does not start");
        check(dma.commands == 0 && dma.trouble.empty(), "never idle: nothing is written");
        dma.channel[0].state = 7;
        check(!malum::ring_dma::stop(port, ring, env) && dma.commands == 0, "never idle: it does not stop");
    }
    { /* the first instruction cannot be fetched: the thread stands in a fault */
        Dma330 dma;
        Clock env;
        env.microsecond = [&] {
            dma.run(1);
            if (dma.channel[0].state == 1) dma.fault(dma.channel[0], "bus");
        };
        Port port{&dma};
        check(!malum::ring_dma::start(port, ring_for(dma, 0, 0x1000, 1024), 0, env),
              "a fault at the start is reported");
        check(dma.channel[0].state == 0, "and the channel is left stopped");
    }
    { /* rings that cannot be */
        Dma330 dma;
        Clock env;
        Port port{&dma};
        const Ring good = ring_for(dma, 0, 0x1000, 1024);
        const auto refused = [&](Ring r, uint32_t first) {
            return !malum::ring_dma::start(port, r, first, env);
        };
        Ring r = good;
        r.bytes = 0;
        check(refused(r, 0), "an empty ring");
        r.bytes = 100;
        check(refused(r, 0), "a ring that is not of whole bursts");
        r.bytes = (2u << 20) + 64;
        check(refused(r, 0), "a ring that is too long");
        r = good;
        r.channel = 8;
        check(refused(r, 0), "a ninth channel");
        check(refused(good, 1024) && refused(good, 4),
              "a first byte that is not in the ring, or not of a burst");
        check(dma.commands == 0, "none of them reached the controller");
    }
}

/* ---- CRU and I2S5, [R1] ---- */

struct Cru : Device {
    std::map<uint32_t, uint32_t> reg{
        {0x1c0, 198},    {0x1c4, 1u << 6 | 2}, {0x1c8, 0}, /* GPLL, 1188 MHz */
        {0x530, 0x00be}, {0x534, 0x03355460},  {0x538, 3}, /* bits of others are set in 0x530 */
        {0x828, 0xffff}, {0x8f8, 0xffff},      {0xaf8, 0x001b},
    };
    uint32_t bad_access = 0, writes = 0;
    uint32_t read(uint32_t o) override {
        /* The upper halves are WO ([R1] pp. 56-57, 102, 119, 158, 196). GPLL's have to be read all the same, and the board does it. */
        if (!reg.count(o) || o >= 0x530) ++bad_access;
        return reg[o];
    }
    void write(uint32_t o, uint32_t v) override {
        ++writes;
        if (!reg.count(o) || o < 0x530) {
            ++bad_access;
        } else if (o == 0x534) {
            reg[o] = v; /* the one without a mask */
        } else {
            const uint32_t mask = v >> 16;
            reg[o] = (reg[o] & ~mask) | (v & mask);
        }
    }
    bool bus_works() { return !(reg[0x8f8] >> 12 & 1) && !(reg[0xaf8] >> 12 & 1); }
    /* MCLK as a fraction: hertz times `under` */
    void mclk(uint64_t &over, uint64_t &under) {
        over = under = 0;
        if ((reg[0x8f8] >> 6 & 7) || (reg[0xaf8] >> 8 & 1) || (reg[0x538] & 3) != 1 || (reg[0x530] >> 10 & 1))
            return;
        const uint64_t m = reg[0x1c0] & 0x3ff, p = reg[0x1c4] & 0x3f, s = reg[0x1c4] >> 6 & 7;
        over = m * 24000000 * (reg[0x534] >> 16);
        under = (p << s) * ((reg[0x530] >> 5 & 31) + 1) * (reg[0x534] & 0xffff);
    }
};

struct I2s : Device {
    Cru &cru;
    std::map<uint32_t, uint32_t> reg;
    static constexpr uint32_t word_us = 16; /* half a frame at 32 kHz, the slowest */
    uint32_t level = 0, words_sent = 0, bad = 0, clearing = 0, us = 0;
    bool clear_hangs = false, underrun = false;
    explicit I2s(Cru &c) : cru(c) { reset(); }
    void reset() {
        reg = {{0x00, 0x7200000f}, {0x08, 0x00071f1f}, {0x10, 0x001f0000},
               {0x14, 0x01f00000}, {0x1c, 0},          {0x38, 0x707}};
        level = clearing = 0;
        underrun = false;
    }
    uint32_t read(uint32_t o) override {
        bad += !cru.bus_works();
        bad += o == 0x14 || o == 0x24; /* they have bits that are WO: [R1] pp. 1534, 1536 */
        switch (o) {
        case 0x0c:
            return level;
        case 0x18:
            return uint32_t{underrun && (reg[0x14] & 2)} << 1;
        case 0x20:
            return clearing != 0;
        }
        bad += !reg.count(o);
        return reg[o];
    }
    void write(uint32_t o, uint32_t v) override {
        bad += !cru.bus_works();
        const bool format = o == 0x00 || o == 0x08 || o == 0x38;
        if (format && ((reg[0x1c] & 1) || clearing))
            ++bad; /* "can be written only when XFER[0] is 0", and after the clearing: [R1] p. 1549 */
        if (o == 0x20) {
            if (v & 1) {
                bad += reg[0x1c] & 1;
                clearing = 3;
            }
            return;
        }
        bad += !reg.count(o);
        if (o == 0x14 && (v & 4)) underrun = false; /* and it stays so for as long as the bit is set */
        reg[o] = v;
    }
    void push(uint32_t words) {
        level += words;
        bad += level > 32;
    }
    bool requests() { return (reg[0x10] >> 8 & 1) && level <= (reg[0x10] & 31); }
    void microsecond() {
        if (!cru.bus_works()) {
            reset();
            return;
        }
        if (clearing && !clear_hangs && --clearing == 0) level = 0;
        if ((reg[0x1c] & 1) && ++us % word_us == 0) {
            if (level) {
                --level;
                ++words_sent;
            } else if (!(reg[0x14] & 4))
                underrun = true;
        }
    }
};

void test_i2s() {
    namespace out = malum::i2s_out;
    check(out::fifo_address == 0xfddf0024 && out::dma_request == 2, "where the DMA controller finds I2S5");
    for (const uint32_t rate : {32000u, 44100u, 48000u}) {
        const std::string name = std::to_string(rate) + " Hz: ";
        Cru cru;
        I2s i2s(cru);
        Clock env;
        env.microsecond = [&] { i2s.microsecond(); };
        Port c{&cru}, p{&i2s};
        const std::map<uint32_t, uint32_t> before = cru.reg;
        const char *wrong = out::prepare(c, p, rate, env);
        check(!wrong, name + (wrong ? wrong : "prepared"));
        uint64_t over, under;
        cru.mclk(over, under);
        check(under && over % under == 0 && over / under == rate * 128ull,
              name + "MCLK is 128 times the rate, exactly");
        const uint32_t sclk_per_frame = ((i2s.reg[0x08] & 0xff) / 2 + 1) * 2;
        check(((i2s.reg[0x38] & 0xff) + 1) * sclk_per_frame == 128, name + "LRCK is the rate");
        check((cru.reg[0x534] & 0xffff) >= 20 * (cru.reg[0x534] >> 16), name + "the divider's rule of 20");
        check((cru.reg[0x530] & 0x1f) == (before.at(0x530) & 0x1f), name + "other clocks keep their choice");
        check((cru.reg[0x8f8] & 0xee3f) == 0xee3f, name + "other gates stay");
        check((cru.reg[0x828] | 1u << 7) == 0xffff && !(cru.reg[0x828] >> 7 & 1),
              name + "of gate 10 only DMAC2's changes");
        check(cru.reg[0xaf8] == 0x001b, name + "other resets stay, ours is over");
        check(cru.bad_access == 0, name + "no other registers of the CRU");
        check(i2s.reg[0x00] == 0x72001017, name + "24 bits, in the upper part of the word, two channels");
        check((i2s.reg[0x08] & 0x3f000000) == 0x10000000, name + "master, as the manual wants it");
        env.delay(100);
        check(i2s.words_sent == 0 && !(i2s.reg[0x1c] & 1), name + "nothing is sent before run");
        while (i2s.requests())
            i2s.push(16);
        check(i2s.level == 32, name + "its requests fill the FIFO, and no more");
        out::run(p);
        env.delay(20 * I2s::word_us);
        check(i2s.words_sent == 20 && !out::take_underrun(p), name + "it sends, no underrun");
        env.delay(20 * I2s::word_us);
        check(out::take_underrun(p), name + "an underrun is seen");
        i2s.push(16);
        out::take_underrun(p); /* one more came until then */
        check(!out::take_underrun(p), name + "and only once");
        /* a second time, while it sends */
        check(!out::prepare(c, p, rate, env) && !(i2s.reg[0x1c] & 1), name + "prepared again while it runs");
        while (i2s.requests())
            i2s.push(16);
        i2s.words_sent = 0;
        out::run(p);
        env.delay(I2s::word_us);
        check(out::stop(p, env), name + "it stops");
        check(i2s.words_sent == 32 && i2s.level == 0, name + "what was in the FIFO is sent before");
        check(!i2s.requests() && !(i2s.reg[0x1c] & 1) && !out::take_underrun(p),
              name + "nothing sent, asked for, reported");
        check(out::stop(p, env), name + "stopping twice does no harm");
        check(i2s.bad == 0, name + "the format is changed only when it is stopped");
    }
    const auto refused = [](std::function<void(Cru &, I2s &)> spoil, uint32_t rate) {
        Cru cru;
        I2s i2s(cru);
        Clock env;
        env.microsecond = [&] { i2s.microsecond(); };
        spoil(cru, i2s);
        Port c{&cru}, p{&i2s};
        const char *text = out::prepare(c, p, rate, env);
        return text && *text && !(i2s.reg[0x1c] & 1) && i2s.words_sent == 0 && !i2s.requests();
    };
    check(refused([](Cru &c, I2s &) { c.reg[0x1c0] = 200; }, 48000), "GPLL at 1200 MHz: a text");
    check(refused([](Cru &c, I2s &) { c.reg[0x1c4] = 2u << 6 | 2; }, 48000),
          "GPLL at half the speed: a text");
    check(refused([](Cru &c, I2s &) { c.reg[0x1c8] = 1; }, 48000), "GPLL with a fraction: a text");
    check(refused([](Cru &c, I2s &) { c.reg[0x1c0] |= 1u << 15; }, 48000), "GPLL bypassed: a text");
    check(refused([](Cru &c, I2s &) { c.reg[0x1c4] = 0; }, 48000), "GPLL with p 0: a text");
    check(refused([](Cru &, I2s &) {}, 96000) && refused([](Cru &, I2s &) {}, 0), "other rates: a text");
    check(refused([](Cru &, I2s &i) { i.clear_hangs = true; }, 48000), "logic that does not clear: a text");
}

/* ---- The transmitter, [R2] ---- */

struct Hdmi : Device {
    static constexpr uint32_t picture =
        1u << 13 | 1u << 12 | 1u << 17 | 1u << 14 | 1u << 3 | 1u << 0; /* AVI, VSI, DRMI, SPDI, GCP, NULL */
    std::map<uint32_t, uint32_t> reg{
        {0x040, 0},
        {0x044, 1u << 10 | 1u << 18},
        {0x820, 0x3 | 0xf << 16},
        {0x82c, 0},
        {0xa9c, 0x7f00},
        {0xaa4, 1u << 15 | 1u << 13},
        {0xaa8, picture},
        {0xe20, 0},
        {0xe40, 0},
        {0xe44, 0},
        {0xe4c, 0xfff00000u | 148500},
        {0xf24, 0},
    };
    /* Every register with a bit that is WO, in the pages of [R2] that we have: pp. 2652-2655, 2668, 2672, 2674, 2675, 2679,
     * 2718-2719, 2922. The board answers a read of 0x82C with a bus error; the model takes the others to be the same. */
    static bool write_only(uint32_t o) {
        return o == 0x040 || o == 0x0ec || o == 0x148 || o == 0x170 || o == 0x80c || o == 0x82c ||
               o == 0xab0 || o == 0xea0;
    }
    uint32_t bus_errors = 0;
    uint32_t bad = 0, other_resets = 0, own_resets = 0, picture_lost = 0, samples_alone = 0, early = 0,
             wrong_order = 0, fifo_clears = 0;
    bool dead = false;
    Hdmi() {
        for (uint32_t o = 0xc20; o < 0xc40; o += 4)
            reg[o] = 0x5a5a5a5a; /* what somebody left there */
        for (uint32_t o = 0xe60; o <= 0xe80; o += 4)
            reg[o] = 0;
    }
    uint32_t read(uint32_t o) override {
        bad += !reg.count(o);
        bus_errors += write_only(o);
        return dead ? 0 : reg[o];
    }
    bool infoframe_is_right() {
        uint32_t sum = 0x84 + (reg[0xc20] >> 8 & 0xff) + (reg[0xc20] >> 16 & 0xff);
        for (uint32_t o = 0xc24; o < 0xc40; o += 4)
            for (uint32_t s = 0; s < 32; s += 8)
                sum += reg[o] >> s & 0xff;
        return (sum & 0xff) == 0 && (reg[0xc20] >> 8 & 0xffff) == 0x0a01 && (reg[0xc24] >> 8 & 0xff) == 1;
    }
    void write(uint32_t o, uint32_t v) override {
        bad += !reg.count(o) || o == 0xe4c;
        if (o == 0x040) {
            own_resets += v == 1u << 10;
            other_resets += (v & ~(1u << 10)) != 0;
            return; /* goes back to 0 */
        }
        if (o == 0x82c) {
            fifo_clears += v == 1;
            return;
        }
        if (o == 0xaa8) {
            picture_lost += (v & picture) != picture;
            const bool samples = v >> 2 & 1, clock = v >> 1 & 1;
            samples_alone += samples && !clock;
            early += samples && (!(reg[0xe40] & 0xfffff) || !(v >> 15 & 1) || !infoframe_is_right());
        }
        if (o == 0xe20 && (v & 1))
            wrong_order += reg[0xe60] == 0; /* "should only be set after the registers are configured" */
        reg[o] = v;
    }
};
struct Grf : Device {
    uint32_t con3 = 0xd000, bad = 0, reads = 0; /* everything but ours */
    uint32_t read(uint32_t) override {
        ++reads; /* its upper half is WO: [R1] p. 789 */
        return con3;
    }
    void write(uint32_t o, uint32_t v) override {
        bad += o != 0x00c;
        con3 = (con3 & ~(v >> 16)) | (v & v >> 16);
    }
};

void test_hdmi() {
    namespace sound = malum::hdmi_sound;
    const struct {
        uint32_t hz, n, status;
    } rates[] = {{32000, 4096, 0x0b03}, {44100, 6272, 0x0b00}, {48000, 6144, 0x0b02}};
    for (const auto &r : rates) {
        const std::string name = "HDMI at " + std::to_string(r.hz) + " Hz: ";
        Hdmi hdmi;
        Grf grf;
        Clock env;
        Port h{&hdmi}, g{&grf};
        for (int time = 0; time < 2; ++time) { /* the second time while samples go */
            const char *wrong = sound::on(h, g, r.hz, env);
            check(!wrong, name + (wrong ? wrong : "on"));
        }
        check(grf.con3 == 0xf000 && grf.bad == 0, name + "I2S5 is connected, the other bits stay");
        check((hdmi.reg[0xe40] & 0x030fffff) == r.n, name + "N");
        check((hdmi.reg[0xe44] & 0xfffffff3) == 0, name + "CTS is the transmitter's own");
        check(hdmi.infoframe_is_right(), name + "the InfoFrame and its sum");
        check(hdmi.reg[0xe60] == 0x0004 && hdmi.reg[0xe64] == r.status, name + "the channel's status");
        check((hdmi.reg[0xaa8] & ~Hdmi::picture) == (1u << 15 | 1u << 2 | 1u << 1),
              name + "InfoFrame, clock, samples");
        check(hdmi.picture_lost == 0 && hdmi.other_resets == 0 && hdmi.own_resets == 2,
              name + "the picture is left alone");
        check(hdmi.samples_alone == 0 && hdmi.early == 0 && hdmi.wrong_order == 0,
              name + "samples only when all else is there");
        check(hdmi.reg[0x044] == 1u << 18, name + "the sound's path is on, other parts stay");
        check((hdmi.reg[0x820] & 0x070030ff) == 0x15, name + "I2S, line 0, ordinary samples");
        check((hdmi.reg[0xa9c] & 0xf100) == 0x7100 && (hdmi.reg[0xaa4] & 0xa000) == 0x2000,
              name + "the picture's schedule stays");
        check(!(hdmi.reg[0xa9c] >> 10 & 1), name + "samples do not wait for metadata that never comes");
        check(sound::measured_cts(h) == 148500, name + "CTS without the bits beside it");
        sound::mute(h);
        check((hdmi.reg[0xaa8] & ~Hdmi::picture) == (1u << 15 | 1u << 1) && hdmi.picture_lost == 0,
              name + "mute: only the samples end");
        check(hdmi.bus_errors == 0 && grf.reads == 0, name + "no read of a register with write-only bits");
        check(hdmi.fifo_clears == 2, name + "the sound's FIFO is emptied each time");
        check(hdmi.bad == 0, name + "no other registers");
    }
    Hdmi hdmi;
    Grf grf;
    Clock env;
    Port h{&hdmi}, g{&grf};
    check(sound::on(h, g, 96000, env) && hdmi.own_resets == 0 && grf.con3 == 0xd000,
          "HDMI: another rate changes nothing");
    hdmi.dead = true;
    check(sound::on(h, g, 48000, env) && !(hdmi.reg[0xaa8] >> 2 & 1),
          "HDMI: a transmitter that does not answer is reported");
}

/* ---- All three, in the order that the headers ask for ---- */

void test_together() {
    Cru cru;
    I2s i2s(cru);
    Dma330 dma;
    Hdmi hdmi;
    Grf grf;
    Clock env;
    env.microsecond = [&] {
        i2s.microsecond();
        dma.run(8);
    };
    dma.wants_burst = [&] { return i2s.requests(); };
    uint64_t words = 0, wrong = 0;
    dma.takes = [&](uint32_t from) {
        i2s.push(1);
        wrong += from != 0x40000000 + words * 4 % 4096;
        ++words;
    };
    Port c{&cru}, p{&i2s}, d{&dma}, h{&hdmi}, g{&grf};
    const Ring ring = ring_for(dma, 0, 0x40000000, 4096);
    check(!malum::i2s_out::prepare(c, p, 48000, env) && !malum::hdmi_sound::on(h, g, 48000, env),
          "together: ready");
    check(malum::ring_dma::start(d, ring, 0, env), "together: the channel starts");
    env.delay(100);
    check(words == 32 && i2s.words_sent == 0, "together: the FIFO is full and waits");
    malum::i2s_out::run(p);
    env.delay(5000 * I2s::word_us);
    check(i2s.words_sent == 5000 && wrong == 0 && i2s.bad == 0 && dma.trouble.empty(),
          "together: it plays round and round");
    check(!malum::i2s_out::take_underrun(p), "together: without an underrun");
    malum::hdmi_sound::mute(h);
    check(malum::i2s_out::stop(p, env) && malum::ring_dma::stop(d, ring, env), "together: it ends");
}

} // namespace

int main() {
    test_ring_dma();
    test_i2s();
    test_hdmi();
    test_together();
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
