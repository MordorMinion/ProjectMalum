/* Checks malum-kext/usb_c_port.hpp and i2c_rk3588.hpp with an FUSB302 and a plug that are pretended.
 * Built and started by test_usb_c.py. */
#include "i2c_rk3588.hpp"
#include "usb_c_port.hpp"

#include <cstdio>
#include <vector>

using namespace malum;
using namespace malum::usb_c;

namespace {

int g_fails = 0;
void check(bool ok, const char *what) {
    if (ok) return;
    std::printf("FAIL %s\n", what);
    ++g_fails;
}

enum Pin { kNothing, kDevice, kCable }; /* open, Rd, Ra */

/* The chip as far as the driver uses it, and the board */
struct World {
    uint8_t regs[0x44] = {};
    Pin cc[2] = {kNothing, kNothing};
    bool answers = true, on = false, short_circuit = false, foreign = false, stopped = false;
    int turned = -1, turns = 0, turns_while_on = 0, pauses = 0, deaf = 0;
    std::vector<int> supply_log;

    World() { regs[reg::kDevice] = 0x81u; }

    bool vbus() const { return foreign || (on && !short_circuit); }
    uint8_t status0() const {
        const uint8_t sw = regs[reg::kSwitches0];
        const int pin = (sw & kMeasure1) ? 0 : 1;
        const bool pulled = regs[reg::kPower] == 0xfu && (sw & kPullUps) == kPullUps;
        Pin is = cc[pin];
        if (pin == 0 && (sw & kPullDown1)) is = kDevice;
        uint8_t v = vbus() ? kVbus : 0u;
        if (pulled && is == kNothing) return v | kOpen | 3u;
        return v | (pulled && is == kDevice ? 1u : 0u);
    }
    bool read(uint8_t r, uint8_t &value) {
        if (!answers || deaf-- > 0) return false;
        if (r == reg::kStatus0) {
            value = status0();
        } else if (r == reg::kStatus1a) {
            /* it stops at a device's resistor only, and with everything set as it needs */
            const bool looks = regs[reg::kControl2] == kLook && regs[reg::kPower] == 0xfu &&
                               regs[reg::kControl0] == kDefaultCurrent && regs[reg::kSwitches0] == 0u;
            value = !looks ? 0u : cc[0] == kDevice ? 1u << 3 : cc[1] == kDevice ? 2u << 3 : 0u;
        } else {
            value = regs[r];
        }
        return true;
    }
    bool write(uint8_t r, uint8_t value) {
        if (!answers) return false;
        if (r == reg::kReset && (value & 1u)) {
            const uint8_t id = regs[reg::kDevice];
            for (uint8_t &x : regs)
                x = 0u;
            regs[reg::kDevice] = id;
            return false; /* it does not acknowledge this one */
        } else {
            regs[r] = value;
        }
        return true;
    }
    void pause() { ++pauses; }
    void supply(bool want) {
        if (want != on) supply_log.push_back(want);
        on = want;
    }
    void turn(bool flipped) {
        turned = flipped;
        ++turns;
        if (on) ++turns_while_on;
    }
};

int steps_until(Port<World> &port, State state, int most) {
    for (int i = 1; i <= most; ++i) {
        port.step();
        if (port.state() == state) return i;
    }
    return 0;
}

void plug_and_pull() {
    for (int side = 0; side < 2; ++side) {
        World w;
        Port<World> port(w);
        uint8_t with, without;
        w.deaf = 2; /* the first transfers */
        check(port.check(with, without) && with == 1u && without == (kOpen | 3u),
              "the chip measures its own resistor");
        check(port.start() && port.state() == State::looking && !w.on, "starts without 5 V");
        for (int i = 0; i < 20; ++i)
            check(!port.step(), "nothing happens at an empty port");
        w.cc[side] = kDevice;
        w.cc[1 - side] = kCable; /* the cable's chip is no device */
        const int steps = steps_until(port, State::attached, 10);
        check(steps == 3, "a device is there after 200 ms");
        check(w.on && w.turned == side && w.turns_while_on == 0, "turned first, then 5 V");
        for (int i = 0; i < 50; ++i)
            port.step();
        check(port.state() == State::attached && w.on, "stays");
        w.cc[side] = w.cc[1 - side] = kNothing;
        port.step();
        check(w.on, "one look is not enough to take the 5 V away");
        w.cc[side] = kDevice;
        port.step();
        w.cc[side] = kNothing;
        port.step();
        check(w.on, "a short gap is none");
        port.step();
        check(!w.on && port.state() == State::draining, "pulled out: off");
        check(steps_until(port, State::looking, 2) == 1, "and looks again");
    }
}

void odd_ones() {
    {
        World w;
        w.regs[reg::kDevice] = 0x42u;
        Port<World> port(w);
        check(!port.start(), "another chip");
        w.answers = false;
        uint8_t with, without;
        check(!port.start() && !port.check(with, without), "no chip");
    }
    {
        World w;
        Port<World> port(w);
        port.start();
        w.cc[0] = w.cc[1] = kCable;
        for (int i = 0; i < 20; ++i)
            port.step();
        check(w.supply_log.empty(), "a cable alone gets no 5 V");
    }
    {
        World w; /* a plug that only just touches */
        Port<World> port(w);
        port.start();
        for (int i = 0; i < 30; ++i) {
            w.cc[0] = i % 2 ? kDevice : kNothing;
            port.step();
        }
        check(w.supply_log.empty(), "a loose plug gets no 5 V");
    }
    {
        World w; /* somebody else's 5 V */
        Port<World> port(w);
        port.start();
        w.foreign = true;
        w.cc[0] = kDevice;
        for (int i = 0; i < 30; ++i)
            port.step();
        check(w.supply_log.empty(), "never against somebody else's 5 V");
        w.foreign = false;
        check(steps_until(port, State::attached, 10) != 0, "and when they are gone it works");
    }
    {
        World w; /* a device that draws too much */
        Port<World> port(w);
        port.start();
        w.cc[1] = kDevice;
        w.short_circuit = true;
        check(steps_until(port, State::refused, 20) != 0 && !w.on, "no 5 V: off again");
        for (int i = 0; i < 100; ++i)
            port.step();
        check(w.supply_log.size() == 2u, "and it is not tried again and again");
        w.cc[1] = kNothing;
        w.short_circuit = false;
        check(steps_until(port, State::looking, 20) != 0, "until it is pulled out");
        w.cc[1] = kDevice;
        check(steps_until(port, State::attached, 20) != 0 && w.on, "the next one gets them");
    }
    {
        World
            w; /* the chip stops answering while a device is there, and has forgotten everything afterwards */
        Port<World> port(w);
        port.start();
        w.cc[0] = kDevice;
        steps_until(port, State::attached, 10);
        w.answers = false;
        for (int i = 0; i < 9; ++i)
            port.step();
        check(w.on && port.failed(), "a few errors do no harm");
        port.step();
        check(!w.on, "nobody knows what is there: off");
        w.answers = true;
        for (uint8_t &x : w.regs)
            x = 0u;
        w.regs[reg::kDevice] = 0x81u;
        check(steps_until(port, State::attached, 20) != 0 && w.on, "back to work");
    }
}

/* ---- the I2C controller ---- */

uint32_t g_time = 0;
void wait_us(uint32_t us) {
    g_time += us;
}
struct Bus {
    uint8_t device = 0x22u, regs[256] = {};
    uint32_t file[0x204 / 4] = {};
    bool stuck = false, held = false; /* held: by a device that wants to send its next byte */
    int starts = 0, stops = 0;

    uint32_t rd32(uint32_t at) { return file[at / 4]; }
    void wr32(uint32_t at, uint32_t v) {
        uint32_t &pending = file[0x1c / 4];
        if (at == 0x1cu) {
            pending &= ~v;
            return;
        }
        file[at / 4] = v;
        if (stuck) return;
        if (held) return;
        if (at == 0x00u && (v & 1u << 3)) ++starts, pending |= 1u << 4;
        if (at == 0x00u && (v & 1u << 4)) ++stops, pending |= 1u << 5;
        if (at == 0x10u) {
            const uint32_t d = file[0x100 / 4];
            if ((d & 0xffu) != uint32_t{device} << 1) {
                pending |= 1u << 6;
            } else {
                regs[d >> 8 & 0xffu] = static_cast<uint8_t>(d >> 16);
                pending |= 1u << 2;
            }
        }
        if (at == 0x14u) {
            if ((file[0x08 / 4] & 0xffu) != (uint32_t{device} << 1 | 1u)) {
                pending |= 1u << 6;
            } else {
                file[0x200 / 4] = regs[file[0x0c / 4] & 0xffu];
                held = (file[0] & 1u << 5) == 0u;
                pending |= 1u << 3;
            }
        }
    }
};

void bus() {
    i2c::Master<Bus, wait_us> m;
    m.set_speed(100u);
    check(m.regs.file[1] == (124u << 16 | 124u), "100 kHz");
    m.set_speed(390u);
    check(m.regs.file[1] == (31u << 16 | 31u), "390 kHz");
    uint8_t v = 0u;
    check(m.write(0x22u, 7u, 0xa5u) && m.regs.regs[7] == 0xa5u, "writes");
    check(m.read(0x22u, 7u, v) && v == 0xa5u, "reads");
    check(!m.write(0x11u, 7u, 1u) && !m.read(0x11u, 7u, v), "a device that is not there");
    check(m.write(0x22u, 7u, 1u) && m.regs.regs[7] == 1u, "and the bus works after it");
    check(m.regs.starts == m.regs.stops, "each start has a stop");
    m.regs.stuck = true;
    g_time = 0;
    check(!m.write(0x22u, 7u, 2u) && g_time <= 4100u, "a dead bus holds nobody up");
}

} // namespace

int main() {
    plug_and_pull();
    odd_ones();
    bus();
    if (!g_fails) std::puts("ok");
    return g_fails != 0;
}
