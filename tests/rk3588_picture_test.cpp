// SPDX-License-Identifier: MIT
/* Tests of rk3588_picture_power.hpp on the PC. Prints "N checks, 0 failed" and ends with 0 when all is well.
 *
 * The models of the PMU and the CRU are made from the manual (Rockchip RK3588 TRM Part 1, V1.0; "p." is its page), with
 * numbers of their own: they use none of the header's constants. Their shape (the timers, the clock that goes on only
 * while somebody waits, the things that get stuck) is taken over from rk3588_vdec_test.cpp. */
#include "rk3588_picture_power.hpp"

#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>

static int failures = 0;
static int checks = 0;
static std::string scene;

static void check(bool good, const char *what, int line) {
    ++checks;
    if (good) return;
    ++failures;
    std::printf("line %d: %s [%s]\n", line, what, scene.c_str());
}
#define CHECK(x) check((x), #x, __LINE__)

/* ------------------------------------------ The models ------------------------------------------ */

using Bits = std::map<uint32_t, uint32_t>; /* offset of a register to bits in it */

enum Stuck { nothing, power_on, power_off, repair, answer, idle, answer_end, idle_end };

struct Dom {
    const char *name;
    /* pp. 1195-1196 and 1206-1207; 1239 and 1265-1266; 1180, 1184 and 1187. -1: has none */
    int power, fix, bus;
    /* The part that is in it, if the test looks at one. */
    uint32_t gate_reg = 0, gates = 0, reset_reg = 0, resets = 0, bus_resets = 0;
    bool inner = false; /* it needs PD_VDPU */

    bool up = false, fixed = false, answered = false, resting = false;
    int power_timer = 0, fix_timer = 0, bus_timer = 0, reset_timer = 0;
    int times_on = 0, times_off = 0;
    Stuck stuck = nothing;
    bool garbage = true;  /* no reset with power and clocks since the power came */
    bool old_job = false; /* it still writes to memory */
    int on_the_bus = 0;   /* what it has begun there and not ended; for the part without a bus unit */
};

/* Whose call it is, and which bits that one may change. */
struct Who {
    const char *name;
    uint32_t idle, repair, power;
    Bits cru;
};
static const Who nobody{"nobody", 0, 0, 0, {}};
/* PD_VDPU's bits (idle 8, repair 9, power 10, gates 0x77 of 0x8B0) are in all three. */
static const Who av1_calls{
    "AV1",
    1u << 9 | 1u << 8,
    1u << 11 | 1u << 9,
    1u << 12 | 1u << 10,
    {{0x58C, 0x1FF}, {0x910, 0x3F}, {0xB10, 0x36}, {0x8B0, 0x77}}}; /* pp. 108, 163, 198, 146 */
static const Who rga_calls{
    "RGA3_0",
    1u << 8,
    1u << 10 | 1u << 9,
    1u << 11 | 1u << 10,
    {{0x490, 0xFF00}, {0x8B4, 0x1C00}, {0xAB4, 0x1C00}, {0x8B0, 0x77}}}; /* pp. 90, 147, 189 */
/* The other decoder: from rk3588_vdec_test.cpp. */
static const Who dec_calls{"RKVDEC0",
                           1u << 6 | 1u << 8,
                           1u << 7 | 1u << 9,
                           1u << 8 | 1u << 10 | 1u << 2,
                           {{0x464, 0xFFFF},
                            {0x468, 0x1FFF},
                            {0x46C, 0x3F},
                            {0x488, 0x67F},
                            {0x8A0, 0x3FF},
                            {0x8B0, 0x77},
                            {0xAA0, 0x3FC}}};

struct Board {
    /* Out of reset: pp. 1179-1180, 1195-1196, 1239-1240. */
    uint32_t idle_request = 0, power_switch = 0xFFF9, repair_on = 0;
    Bits cru{{0x490, 0x2121},
             {0x58C, 0x0002},
             {0x8B4, 0},
             {0x910, 0},
             {0xAB4, 0},
             {0xB10, 0}, /* pp. 90, 108, ... */
             /* the other decoder's, and PD_VDPU's: from rk3588_vdec_test.cpp */
             {0x464, 0x8100},
             {0x468, 0x1801},
             {0x46C, 1},
             {0x488, 0x21},
             {0x8A0, 0},
             {0x8B0, 0},
             {0xAA0, 0}};

    Dom vcodec{"VD_VCODEC", 2, -1, -1};
    Dom vdpu{"PD_VDPU", 10, 9, 8, 0x8B0, 0x77}; /* p. 146 */
    Dom av1{"PD_AV1", 12, 11, 9, 0x910, 0x3F, 0xB10, 0x36, 0x12, true};
    Dom rga{"PD_RGA30", 11,    10,     -1, 0x8B4,
            0x1C00,     0xAB4, 0x1C00, 0,  true}; /* no bus unit: table 7-1, p. 1094 */
    Dom dec{"PD_RKVDEC0", 8, 7, 6, 0x8A0, 0x3FF, 0xAA0, 0x3FC, 0x60, true};
    Dom *all[5] = {&vcodec, &vdpu, &av1, &rga, &dec};

    const Who *who = &nobody;
    int repair_time = 30;
    int accesses = 0, moment = -1;   /* before access number `moment`, */
    std::function<void()> meanwhile; /* this happens */

    std::string wrong;
    void bad(const std::string &what) {
        if (wrong.empty()) wrong = std::string(who->name) + ": " + what;
    }

    /* A clock runs if its gate is open and its source is one of which something is known. */
    bool sources(const Dom &d) const {
        if (&d == &av1) return (cru.at(0x58C) >> 5 & 3) < 2; /* p. 108 */
        if (&d == &rga) return cru.at(0x490) >> 13 < 2;      /* p. 90 */
        return true;
    }
    bool clocked(const Dom &d) const { return !(cru.at(d.gate_reg) & d.gates) && sources(d); }
    bool outer_works() const { return vdpu.up && clocked(vdpu) && !vdpu.resting; }
    bool bus_works(const Dom &d) const {
        return d.up && clocked(d) && (!d.inner || (outer_works() && !(cru.at(d.reset_reg) & d.bus_resets)));
    }
    bool usable(const Dom &d) const {
        return outer_works() && vdpu.fixed && !vdpu.answered && !(idle_request >> 8 & 1) && d.up && d.fixed &&
               clocked(d) && !d.answered && !d.resting && !(d.bus >= 0 && idle_request >> d.bus & 1) &&
               !(cru.at(d.reset_reg) & d.resets) && !d.garbage;
    }

    void tick() {
        for (Dom *d : all) {
            const bool want = !(power_switch >> d->power & 1);
            if (want == d->up)
                d->power_timer = 0;
            else if (d->stuck != (want ? power_on : power_off) && ++d->power_timer == 20) {
                d->up = want;
                d->power_timer = d->fix_timer = 0;
                d->fixed = d->answered = d->resting = false;
                ++(want ? d->times_on : d->times_off);
                d->garbage = true;
                if (!want) {
                    if (d->on_the_bus)
                        bad(std::string(d->name) + " lost its power with something on the bus");
                    d->old_job = false;
                }
            }
            if (d->up && d->fix >= 0 && !d->fixed && (repair_on >> d->fix & 1) && d->stuck != repair &&
                ++d->fix_timer >= repair_time)
                d->fixed = true;
            if (d->inner) {
                if (d->up && clocked(*d) && (cru.at(d->reset_reg) & d->resets) == d->resets) {
                    if (++d->reset_timer >= 5) d->garbage = d->old_job = false;
                } else
                    d->reset_timer = 0;
            }
            if (d == &rga) { /* made up, not from the manual: a core without a clock (QUESTIONS.md, Q2) */
                const uint32_t g = cru.at(0x8B4);
                if (d->up && d->old_job && !(g & 0x1000))
                    d->on_the_bus = 30;
                else if (d->on_the_bus && !(g & 0x0C00) && outer_works())
                    --d->on_the_bus;
            }
            if (d->bus < 0 || !bus_works(*d)) continue;
            const bool rest = idle_request >> d->bus & 1;
            if (d->answered == rest && d->resting == rest) {
                d->bus_timer = 0;
                continue;
            }
            ++d->bus_timer;
            if (d->bus_timer >= 5 && d->stuck != (rest ? answer : answer_end)) d->answered = rest;
            if (d->bus_timer >= 9 && d->stuck != (rest ? idle : idle_end)) d->resting = rest;
            if (d->answered == rest && d->resting == rest) d->bus_timer = 0;
        }
    }

    void access() {
        if (accesses++ == moment) {
            const Who *before = who;
            meanwhile();
            who = before;
        }
    }
    /* The upper half names the bits that change: so at every register that is written here. */
    void put(uint32_t &reg, uint32_t value, uint32_t may, const std::string &name) {
        const uint32_t mask = value >> 16;
        if (mask & ~may) bad(name + ": bits that are not its own");
        if (value & 0xFFFF & ~mask) bad(name + ": a value without its write enable");
        reg = (reg & ~mask) | (value & mask);
    }
    uint32_t pmu_read(uint32_t offset) {
        uint32_t v = 0;
        switch (offset) {
        case 0x810C: /* p. 1179 */
            return idle_request;
        case 0x814C: /* p. 1195 */
            return power_switch;
        case 0x8204: /* p. 1238 */
            return repair_on;
        case 0x8118: /* p. 1182 */
            for (Dom *d : all)
                if (d->bus >= 0) v |= uint32_t{d->answered} << d->bus;
            return v;
        case 0x8120: /* p. 1185 */
            for (Dom *d : all)
                if (d->bus >= 0) v |= uint32_t{d->resting} << d->bus;
            return v;
        case 0x8180: /* p. 1204: 1 is down */
            for (Dom *d : all)
                v |= uint32_t{!d->up} << d->power;
            return v;
        case 0x8290: /* p. 1264 */
            for (Dom *d : all)
                if (d->fix >= 0) v |= uint32_t{d->fixed} << d->fix;
            return v;
        }
        bad("PMU: read of another register");
        return 0;
    }
    void pmu_write(uint32_t offset, uint32_t value) {
        switch (offset) {
        case 0x810C:
            put(idle_request, value, who->idle, "idle request");
            if (value >> 16 & value & 0x100) bad("PD_VDPU's bus unit, which others use, was asked to rest");
            return;
        case 0x8204:
            put(repair_on, value, who->repair, "memory repair");
            return;
        case 0x814C: {
            const uint32_t before = power_switch;
            put(power_switch, value, who->power, "power switch");
            const uint32_t on = before & ~power_switch, off = power_switch & ~before;
            for (Dom *d : all) {
                if (on >> d->power & 1) {
                    if (d->fix >= 0 && !(repair_on >> d->fix & 1))
                        bad(std::string(d->name) + " on without repair"); /* p. 1269, flow 3, step 1 */
                    if (d->inner && !(vdpu.up && vdpu.fixed && !vdpu.resting && !vdpu.answered))
                        bad(std::string(d->name) + " on before PD_VDPU"); /* pp. 1268-1269 */
                }
                if (off >> d->power & 1) {
                    if (!d->inner) bad(std::string(d->name) + ", which others use, was switched off");
                    if (d->bus >= 0 && !(d->answered && d->resting && idle_request >> d->bus & 1))
                        bad(std::string(d->name) +
                            " off while its bus unit was not at rest"); /* p. 1269, flow 1 */
                }
            }
            return;
        }
        }
        bad("PMU: write to another register");
    }
    uint32_t cru_read(uint32_t offset) {
        if (cru.count(offset)) return cru[offset];
        bad("CRU: read of another register");
        return 0;
    }
    void cru_write(uint32_t offset, uint32_t value) {
        if (!cru.count(offset)) return bad("CRU: write to another register");
        const auto may = who->cru.find(offset);
        put(cru[offset], value, may == who->cru.end() ? 0 : may->second, "CRU " + std::to_string(offset));
        const uint32_t set = value >> 16 & value;
        if (offset == 0x8B0 && set) bad("a clock of PD_VDPU, which others use, was stopped");
        for (Dom *d : {&av1, &rga, &dec})
            if (offset == d->reset_reg && (set & d->resets) && d->up)
                bad(std::string(d->name) + ": reset with power, while something may be on the bus");
    }
};

struct Side { /* the interface has one type for both */
    Board &b;
    bool is_pmu;
    uint32_t rd32(uint32_t o) {
        b.access();
        return is_pmu ? b.pmu_read(o) : b.cru_read(o);
    }
    void wr32(uint32_t o, uint32_t v) {
        b.access();
        if (is_pmu)
            b.pmu_write(o, v);
        else
            b.cru_write(o, v);
    }
};

/* Time goes on only while somebody waits. */
struct Time {
    Board &b;
    uint32_t longest = 0;
    template <class F> bool wait(uint32_t us, F done) {
        if (us > longest) longest = us;
        for (uint32_t t = 0;; ++t) {
            if (done()) return true;
            if (t == us) return false;
            b.tick();
        }
    }
    void delay(uint32_t us) {
        while (us--)
            b.tick();
    }
};

/* ------------------------------------------- The tests ------------------------------------------ */

struct Unit {
    const Who *who;
    Dom Board::*dom;
    const char *(*on)(Side &, Side &, Time &);
    const char *(*restart)(Side &, Side &, Time &);
};
static const Unit av1_unit{&av1_calls, &Board::av1, malum::av1_power::on<Side, Time>,
                           malum::av1_power::restart<Side, Time>};
static const Unit rga_unit{&rga_calls, &Board::rga, malum::rga_power::on<Side, Time>,
                           malum::rga_power::restart<Side, Time>};
static const Unit dec_unit{&dec_calls, &Board::dec, malum::vdec_power::on<Side, Time>,
                           malum::vdec_power::restart<Side, Time>};
static const Unit *const ours[] = {&av1_unit, &rga_unit};
static const Unit *const units[] = {&av1_unit, &rga_unit, &dec_unit};

static const char *call(Board &b, const Unit &u, bool restart) {
    Side pmu{b, true}, cru{b, false};
    Time time{b};
    b.who = u.who;
    const char *what = (restart ? u.restart : u.on)(pmu, cru, time);
    b.who = &nobody;
    CHECK(time.longest <= 10000); /* [S] */
    return what;
}
static bool well(Board &b, const char *what) {
    if (what) std::printf("  %s\n", what);
    if (!b.wrong.empty()) std::printf("  %s\n", b.wrong.c_str());
    return !what && b.wrong.empty();
}

/* p. 108 and p. 90, with GPLL at 1188 MHz and CPLL at 1500 [M] */
static uint32_t pll(uint32_t source, uint32_t div) {
    return (source == 0 ? 1188u : source == 1 ? 1500u : 0u) / (div + 1);
}
static void check_speed(const Board &b, const Unit &u) {
    const uint32_t a = b.cru.at(0x58C), r = b.cru.at(0x490);
    if (&u == &av1_unit) CHECK(pll(a >> 5 & 3, a & 31) == 396 && (a >> 7 & 3) == 0);
    if (&u == &rga_unit) CHECK(pll(r >> 13 & 7, r >> 8 & 31) == 750);
}

enum class Power { all_off, outer_on, all_on };
static const Power all_power[] = {Power::all_off, Power::outer_on, Power::all_on};
static const char *const name_power[] = {"all off", "outer domain on", "all on"};

static void lift(Board &b, Dom &d) {
    b.power_switch &= ~(1u << d.power);
    d.up = true;
    d.garbage = false;
    if (d.fix >= 0) {
        b.repair_on |= 1u << d.fix;
        d.fixed = true;
    }
}
/* `noise` goes into every bit that the unit may not change. The part's own bits have what they have after a reset. */
static void set_up(Board &b, const Unit &u, Power p, uint32_t noise) {
    b.idle_request = noise & 0xFFFF & ~u.who->idle;
    b.repair_on = noise & 0xFFFF & ~u.who->repair;
    b.power_switch = (noise & 0xFFFF & ~u.who->power) | u.who->power;
    for (auto &[offset, value] : b.cru) {
        const auto own = u.who->cru.find(offset);
        const uint32_t mask = own == u.who->cru.end() ? 0 : own->second;
        value = (value & mask) | (noise & 0xFFFF & ~mask);
    }
    for (Dom *d : b.all) /* the others are as their bits in the switch say */
        if (!(u.who->power >> d->power & 1) && !(b.power_switch >> d->power & 1)) d->up = true;
    if (p != Power::all_off) lift(b, b.vdpu);
    if (p == Power::all_on) lift(b, b.*u.dom);
}
static bool others_same(const Board &b, const Board &before, const Unit &u) {
    bool same = !((b.idle_request ^ before.idle_request) & ~u.who->idle) &&
                !((b.repair_on ^ before.repair_on) & ~u.who->repair) &&
                !((b.power_switch ^ before.power_switch) & ~u.who->power);
    for (const auto &[offset, value] : b.cru) {
        const auto own = u.who->cru.find(offset);
        same = same && !((value ^ before.cru.at(offset)) & ~(own == u.who->cru.end() ? 0 : own->second));
    }
    for (int i = 0; i < 5; ++i)
        if (b.all[i] != &(b.*u.dom)) same = same && b.all[i]->times_off == 0;
    return same;
}

/* Board has pointers into itself, so what is to be compared later is made a second time, not copied. */
static void test_on(const Unit &u) {
    for (uint32_t noise : {0u, 0xFFFFu, 0xA5A5u, 0x5A5Au})
        for (Power p : all_power) {
            scene = std::string(u.who->name) + " on, " + name_power[static_cast<int>(p)] + ", noise " +
                    std::to_string(noise);
            Board b, before;
            set_up(b, u, p, noise);
            set_up(before, u, p, noise);
            b.repair_time = noise ? 30 : 1; /* a quick repair must not make the reset too short */
            const Dom &d = b.*u.dom;
            for (int round = 0; round < 2; ++round) { /* and once more */
                CHECK(well(b, call(b, u, false)));
                CHECK(b.usable(d));
                check_speed(b, u);
                CHECK(others_same(b, before, u));
                CHECK(d.times_off == 0 && d.times_on == (p == Power::all_on ? 0 : 1));
                CHECK(b.vdpu.times_on == (p == Power::all_off ? 1 : 0));
            }
        }

    scene = std::string(u.who->name) +
            " on, all has power, but at rest, without clocks, in reset, at other speeds";
    Board b;
    set_up(b, u, Power::all_on, 0);
    Dom &d = b.*u.dom;
    b.idle_request = u.who->idle;
    b.vdpu.answered = b.vdpu.resting = true;
    if (d.bus >= 0) d.answered = d.resting = true;
    b.cru[0x8B0] = 0x77;
    b.cru[d.gate_reg] = d.gates;
    b.cru[d.reset_reg] = d.resets;
    b.cru[0x58C] = 0x1C0;
    b.cru[0x490] = 0x7F21;
    CHECK(well(b, call(b, u, false)));
    CHECK(b.usable(d) && d.times_off == 0);
    check_speed(b, u);
}

/* Each thing that is waited for does not happen. The text names the domain. */
static void test_on_stuck(const Unit &u) {
    for (Dom Board::*which : {&Board::vdpu, u.dom})
        for (Stuck s : {power_on, repair, answer_end, idle_end}) {
            Board b;
            Dom &d = b.*which;
            const bool bus = s == answer_end || s == idle_end, outer = &d == &b.vdpu;
            if (bus && d.bus < 0) continue;
            scene = std::string(u.who->name) + " on, " + d.name + " stuck at " + std::to_string(s);
            set_up(b, u, bus ? Power::all_on : outer ? Power::all_off : Power::outer_on, 0);
            d.stuck = s;
            if (bus) {
                b.idle_request |= 1u << d.bus;
                d.answered = d.resting = true;
            }
            for (int round = 0; round < 2; ++round) { /* a second call does not take it for done */
                const char *what = call(b, u, false);
                CHECK(what && std::strstr(what, d.name) == what);
                CHECK(what && std::strstr(what, bus ? "bus unit" : s == repair ? "repair" : "power"));
                CHECK(b.wrong.empty());
                CHECK(!outer || (b.*u.dom).times_on == 0); /* nothing further in was switched on */
            }
            d.stuck = nothing;
            CHECK(well(b, call(b, u, false)));
            CHECK(b.usable(b.*u.dom));
        }
}

static void test_restart(const Unit &u) {
    for (uint32_t noise : {0u, 0xFFFFu, 0xA5A5u, 0x5A5Au}) {
        scene = std::string(u.who->name) + " restart, noise " + std::to_string(noise);
        Board b, before;
        set_up(b, u, Power::all_off, noise);
        set_up(before, u, Power::all_off, noise);
        Dom &d = b.*u.dom;
        CHECK(well(b, call(b, u, false)));
        for (int round = 1; round <= 3; ++round) {
            d.old_job = true;
            d.on_the_bus = d.bus < 0 ? 30 : 0;
            CHECK(well(b, call(b, u, true))); /* the model watches what comes before the power goes */
            CHECK(!d.old_job && b.usable(d));
            CHECK(d.times_off == round);
            CHECK(others_same(b, before, u));
            check_speed(b, u);
        }
    }

    scene = std::string(u.who->name) + " restart, nothing is on";
    {
        Board b;
        set_up(b, u, Power::all_off, 0);
        CHECK(well(b, call(b, u, true)));
        CHECK(b.usable(b.*u.dom));
    }
    scene = std::string(u.who->name) + " restart, its clocks are stopped";
    {
        Board b;
        set_up(b, u, Power::all_on, 0);
        Dom &d = b.*u.dom;
        b.cru[d.gate_reg] = d.gates;
        d.old_job = true;
        CHECK(well(b, call(b, u, true)));
        CHECK(!d.old_job && b.usable(d) && d.times_off == 1);
    }

    for (Stuck s : {answer, idle, power_off, power_on, repair, answer_end, idle_end}) {
        Board b;
        Dom &d = b.*u.dom;
        const bool rest = s == answer || s == idle;
        if (d.bus < 0 && (rest || s == answer_end || s == idle_end)) continue;
        for (bool late : {false, true}) { /* it comes loose just before the next call, or in between */
            scene =
                std::string(u.who->name) + " restart, stuck at " + std::to_string(s) + (late ? ", late" : "");
            CHECK(well(b, call(b, u, false)));
            d.old_job = true;
            d.stuck = s;
            const int off = d.times_off;
            for (int round = 0; round < 2; ++round) {
                const char *what = call(b, u, true);
                CHECK(what && std::strstr(what, d.name) == what);
                CHECK(b.wrong.empty());
                CHECK(!rest || (d.times_off == off && (b.idle_request >> d.bus & 1))); /* the request stays */
                CHECK(b.vdpu.times_off == 0);
            }
            d.stuck = nothing;
            if (late)
                for (int i = 0; i < 200; ++i)
                    b.tick();
            CHECK(well(b, call(b, u, true)));
            CHECK(!d.old_job && b.usable(d));
        }
    }
}

/* The three in turns, in every order: each has what it needs, and a job of the others goes on. */
static void test_in_turns() {
    static const int orders[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    for (const auto &order : orders) {
        scene = "in turns, from unit " + std::to_string(order[0]) + ", " + std::to_string(order[1]);
        Board b;
        for (int i = 0; i < 3; ++i) {
            CHECK(well(b, call(b, *units[order[i]], false)));
            for (int j = 0; j <= i; ++j)
                CHECK(b.usable(b.*units[order[j]]->dom));
        }
        for (int i : order)
            for (bool restart : {true, false}) {
                for (const Unit *u : units)
                    (b.*u->dom).old_job = true;
                CHECK(well(b, call(b, *units[i], restart)));
                for (const Unit *u : units) {
                    CHECK(b.usable(b.*u->dom));
                    CHECK((b.*u->dom).old_job == !(restart && u == units[i]));
                }
            }
        CHECK(b.vdpu.times_on == 1 && b.vdpu.times_off == 0);
        for (const Unit *u : units)
            CHECK((b.*u->dom).times_off == 1);
    }
}

/* A whole call of one falls between any two accesses of a call of another. */
static void test_in_between() {
    for (const Unit *a : units)
        for (const Unit *c : units)
            for (int kind = 0; kind < 8; ++kind) {
                if (a == c) continue;
                const bool first = kind & 1, second = kind & 2, started = kind & 4;
                int moment = 0, fired = 1;
                for (; fired; ++moment) {
                    scene = std::string(c->who->name) + (second ? " restart" : " on") + " inside of " +
                            a->who->name + (first ? " restart" : " on") +
                            (started ? ", all on" : ", all off") + ", at access " + std::to_string(moment);
                    Board b;
                    if (started)
                        for (const Unit *u : units) {
                            call(b, *u, false);
                            (b.*u->dom).old_job = true;
                        }
                    fired = 0;
                    b.accesses = 0;
                    b.moment = moment;
                    b.meanwhile = [&] {
                        ++fired;
                        CHECK(well(b, call(b, *c, second)));
                    };
                    CHECK(well(b, call(b, *a, first)));
                    CHECK(b.usable(b.*a->dom) && (!fired || b.usable(b.*c->dom)));
                    CHECK(b.vdpu.times_off == 0 && b.vcodec.times_off == 0);
                    if (started)
                        for (const Unit *u : units) {
                            const bool gone = (u == a && first) || (u == c && second && fired);
                            CHECK(b.usable(b.*u->dom) && (b.*u->dom).old_job == !gone);
                        }
                }
                CHECK(moment > 10);
            }
}

int main() {
    for (const Unit *u : ours) {
        test_on(*u);
        test_on_stuck(*u);
        test_restart(*u);
    }
    test_in_turns();
    test_in_between();
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
