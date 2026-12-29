// SPDX-License-Identifier: MIT
/* Programs, their memory and their jobs (rk3588_vdec_space.hpp, rk3588_vdec_jobs.hpp) with a decoder made for the test: it goes through the
 * page tables for each address of a job, as the real one does. Built and started by test_rk3588_vdec_jobs.py. */
#include "rk3588_vdec_jobs.hpp"
#include "rk3588_vdec_space.hpp"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <vector>

using namespace malum;
using namespace malum::vdec;

static int checks, failures;
static void check(bool good, const char *what, int line) {
    ++checks;
    if (good) return;
    if (++failures < 20) std::printf("line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)

/* ---- Memory in pieces, and what was given back ---- */

static std::map<uint64_t, int> g_held; /* page -> who holds it */
static uint64_t g_next_page = 0x1'4000'0000;
static int g_open;
struct Pieces {
    int id;
    uint64_t pa, size;
    uint32_t pieces; /* each a page apart from the next */
    bool broken;     /* the last piece has no address */
    uint64_t bytes() const { return size; }
    bool piece(uint64_t offset, uint64_t &at, uint64_t &bytes) const {
        const uint64_t each = size / pieces, n = offset / each;
        if (broken && n == pieces - 1) return false;
        at = pa + offset + n * kPageBytes;
        bytes = (n + 1) * each - offset;
        return true;
    }
    void close() {
        CHECK(id != 0);
        --g_open;
        for (uint64_t at = 0; at < size; at += kPageBytes)
            CHECK(g_held.erase(pa + at + at / (size / pieces) * kPageBytes) == 1);
    }
};
static int g_id;
static Pieces memory(uint32_t pages, uint32_t pieces = 1, bool broken = false) {
    Pieces m{++g_id, g_next_page, uint64_t{pages} * kPageBytes, pieces, broken};
    g_next_page += m.size + (pieces + 1) * kPageBytes;
    if (g_next_page > 0x3'8000'0000) g_next_page = 0x1'4000'0000;
    ++g_open;
    for (uint64_t at = 0; at < m.size; at += kPageBytes)
        g_held[m.pa + at + at / (m.size / pieces) * kPageBytes] = m.id;
    return m;
}

/* ---- The chip ---- */

struct Chip {
    std::vector<uint32_t> tables = std::vector<uint32_t>(size_t{kTables} * kTableWords, 0xffffffff); /* nobody has cleared it */
    static constexpr uint64_t kTablesAt = 0x1'0000'0000;
    uint32_t reg[0x800 / 4] = {};
    struct Mmu {
        uint32_t table = 0, status = 0;
        std::map<uint32_t, uint32_t> kept; /* what it remembers of the tables */
        int starts = 0, forgets = 0;
    } mmu[2];
    uint32_t request = 1u << 6 | 1u << 8, off = 1u << 8 | 1u << 10, repair = 0, resets = 0;
    uint32_t cru[0x1000 / 4] = {};
    bool never_ends = false, deaf_bus = false, deaf_mmu = false, published = false, running = false;
    int jobs = 0, power_cycles = 0;
    std::set<uint32_t> written;       /* registers of the core since the last look */
    std::vector<uint64_t> reached;    /* pages that the last job got at */

    uint32_t word(uint64_t pa) const {
        const uint64_t at = pa - kTablesAt;
        CHECK(at < tables.size() * 4);
        return at < tables.size() * 4 ? tables[at / 4] : 0;
    }
    /* 0: no page */
    uint64_t find(Mmu &m, uint32_t va) {
        const uint32_t page = va >> 12;
        if (!m.kept.count(page)) {
            const uint32_t first = word(iommu::entry_address(m.table) + 4 * (va >> 22));
            const uint32_t second = first & 1 ? word(iommu::entry_address(first) + 4 * (page & 1023)) : 0;
            m.kept[page] = second;
        }
        return m.kept[page] & 1 ? iommu::entry_address(m.kept[page]) : 0;
    }
    /* The job: registers 128 to 131 are addresses, the first two to read, the others to write */
    void work() {
        ++jobs;
        CHECK(published);
        reached.clear();
        running = true;
        if (never_ends) return;
        uint32_t status = 1u << 1 | 1u << 2;
        for (int i = 0; i < 4; ++i) {
            const uint32_t va = reg[0x100 / 4 + 128 + i];
            if (va == 0) continue;
            Mmu &m = mmu[i / 2];
            CHECK((m.status & 5) == 1); /* paging, and not stalled */
            const uint64_t pa = find(m, va);
            if (pa == 0)
                status |= 1u << 4;
            else
                reached.push_back(pa);
        }
        running = false;
        reg[0x100 / 4 + VDEC_STATUS] = status;
    }
    void all_off() {
        for (uint32_t &r : reg)
            r = 0xdeadbeef; /* nothing is known of it */
        reg[0x100 / 4 + VDEC_STATUS] = 0;
        for (Mmu &m : mmu)
            m = {.table = 0, .status = 0, .kept = {}, .starts = m.starts, .forgets = m.forgets};
        running = false;
        ++power_cycles;
    }
};

struct Core {
    Chip *c;
    uint32_t rd32(uint32_t at) const {
        CHECK((c->off & 1u << 8) == 0); /* a read without power stops the processor */
        for (int i = 0; i < 2; ++i)
            if (at >= Jobs<Core>::kMmu[i] && at < Jobs<Core>::kMmu[i] + 0x40) {
                const uint32_t r = at - Jobs<Core>::kMmu[i];
                return r == 0 ? c->mmu[i].table : r == 4 ? c->mmu[i].status : 0;
            }
        return c->reg[at / 4];
    }
    void wr32(uint32_t at, uint32_t v) const {
        CHECK((c->off & 1u << 8) == 0);
        CHECK(!c->running || at == Jobs<Core>::kStatus);
        for (int i = 0; i < 2; ++i)
            if (at >= Jobs<Core>::kMmu[i] && at < Jobs<Core>::kMmu[i] + 0x40) {
                Chip::Mmu &m = c->mmu[i];
                const uint32_t r = at - Jobs<Core>::kMmu[i];
                if (r == 0) m.table = v, ++m.starts;
                if (r != 8 || c->deaf_mmu) return;
                if (v == 0) m.status |= 1;
                if (v == 2) m.status |= 4;
                if (v == 3) m.status &= ~4u;
                if (v == 4) m.kept.clear(), ++m.forgets;
                if (v == 6) m.status = 0;
                return;
            }
        c->written.insert(at);
        c->reg[at / 4] = v;
        if (at == 0x100 + VDEC_START * 4 && (v & 1)) c->work();
    }
};
struct Pmu {
    Chip *c;
    uint32_t rd32(uint32_t at) const {
        switch (at) {
        case 0x810C:
        case 0x8118:
        case 0x8120:
            return c->deaf_bus && at != 0x810C ? 0 : c->request;
        case 0x814C:
        case 0x8180:
            return c->off;
        case 0x8204:
            return c->repair;
        case 0x8290:
            return c->repair & ~(c->off >> 1); /* bits 7 and 9 for 8 and 10 */
        }
        CHECK(!"another register of the PMU");
        return 0;
    }
    void wr32(uint32_t at, uint32_t v) const {
        uint32_t &r = at == 0x810C ? c->request : at == 0x814C ? c->off : c->repair;
        const uint32_t before = c->off;
        r = (r & ~(v >> 16)) | (v & v >> 16);
        if ((c->off & ~before) & 1u << 8) c->all_off();
    }
};
struct Cru {
    Chip *c;
    uint32_t rd32(uint32_t at) const { return c->cru[at / 4]; }
    void wr32(uint32_t at, uint32_t v) const {
        c->cru[at / 4] = (c->cru[at / 4] & ~(v >> 16)) | (v & v >> 16);
    }
};
/* Jobs wants one type for the three */
struct Registers {
    Chip *c;
    int which;
    uint32_t rd32(uint32_t at) const {
        return which == 0 ? Core{c}.rd32(at) : which == 1 ? Pmu{c}.rd32(at) : Cru{c}.rd32(at);
    }
    void wr32(uint32_t at, uint32_t v) const {
        which == 0 ? Core{c}.wr32(at, v) : which == 1 ? Pmu{c}.wr32(at, v) : Cru{c}.wr32(at, v);
    }
};
struct Env {
    Chip *c;
    template <class F> bool wait(uint32_t, F done) { return done() || done(); }
    void delay(uint32_t) {}
    void publish() { c->published = true; }
};

/* A second device with the same buffers */
struct Second {
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> *mapped; /* client and address -> bytes */
    int *refuse;                                               /* counts down to a refusal */
    int *left;                                                 /* how many clients are gone */
    bool map(uint32_t client, uint32_t address, const auto &m) {
        if (refuse && *refuse > 0 && --*refuse == 0) return false;
        if (mapped) (*mapped)[{client, address}] = m.bytes();
        return true;
    }
    void unmap(uint32_t client, uint32_t address, uint64_t) {
        if (mapped) mapped->erase({client, address});
    }
    void gone(uint32_t client) {
        if (left) ++*left;
        if (mapped)
            for (const auto &[key, bytes] : *mapped)
                CHECK(key.first != client);
    }
};

using Programs = Space<Pieces, Second>;
struct Bench {
    Chip chip;
    std::unique_ptr<Programs> programs{new Programs()};
    Jobs<Registers> jobs{};
    Env env{&chip};
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> second;
    int refuse = 0, left = 0;
    Bench() {
        programs->begin(chip.tables.data(), Chip::kTablesAt);
        programs->other() = {&second, &refuse, &left};
        jobs.core = {&chip, 0};
        jobs.pmu = {&chip, 1};
        jobs.cru = {&chip, 2};
    }
    /* A job with these addresses. Its status */
    uint32_t run(const void *owner, uint32_t a, uint32_t b = 0, uint32_t c = 0) {
        vdec_job job{};
        for (uint32_t &r : job.reg)
            r = 0xffffffff;
        job.reg[128] = a;
        job.reg[129] = 0;
        job.reg[130] = b;
        job.reg[131] = c;
        chip.published = false;
        chip.written.clear();
        const Programs::Client *client = programs->client(owner);
        CHECK(client != nullptr);
        if (!client || jobs.begin(programs->table(*client), job, env) != Jobs<Registers>::Began::yes) return 0;
        return jobs.take_status();
    }
    /* All tables are free again, for a program that takes nearly all of them: 4 MiB of addresses for each */
    bool all_tables_free() {
        static const char last = 0;
        bool ok = programs->open(&last) == Programs::Opened::yes;
        for (int i = 0; ok && i < 14; ++i) {
            Pieces m = memory(65536);
            ok = programs->add(&last, m) != 0;
        }
        programs->close(&last);
        return ok;
    }
};

static const char A = 0, B = 0; /* two programs */
static bool good(uint32_t status) {
    return Jobs<Registers>::good(status);
}

static void test_a_job() {
    Bench t;
    CHECK(!t.jobs.powered());
    CHECK(t.jobs.power_on(t.env) == nullptr && t.jobs.powered());
    CHECK(t.programs->open(&A) == Programs::Opened::yes);
    Pieces m = memory(6, 3);
    const uint32_t handle = t.programs->add(&A, m), at = t.programs->buffer(&A, handle)->address;
    CHECK(good(t.run(&A, at + 0x2010, at + 0x5000)));
    CHECK(t.chip.reached == (std::vector<uint64_t>{m.pa + 0x3000, m.pa + 0x7000})); /* the 2nd and the 3rd piece */
    /* The program asked for no interrupt, and for things in registers that are not its own. */
    CHECK((t.chip.reg[0x100 / 4 + 11] & 1u << 4) == 0 && (t.chip.reg[0x100 / 4 + 11] | 1u << 4) == 0xffffffff);
    for (uint32_t i = 0; i < 8; ++i)
        CHECK(!t.chip.written.count(0x100 + i * 4));
    for (uint32_t i = VDEC_STATUS + 1; i < VDEC_STATUS + VDEC_STATUS_COUNT; ++i)
        CHECK(!t.chip.written.count(0x100 + i * 4));
    CHECK(t.chip.reg[0x100 / 4 + VDEC_START] == 1);
    vdec_result result{};
    t.jobs.result(6, result);
    CHECK(result.status[0] == 6 && result.status[1] == t.chip.reg[0x100 / 4 + VDEC_STATUS + 1]);
    /* The page behind it is empty, and so is the one before. */
    CHECK(!good(t.run(&A, at + 0x6000)) && t.chip.reached.empty());
    CHECK(!good(t.run(&A, at - 0x1000)) && t.chip.reached.empty());
    /* Between two buffers there is an empty page, also when the first one ends where the next could begin. */
    Pieces n = memory(16), o = memory(1);
    const uint32_t first = t.programs->buffer(&A, t.programs->add(&A, n))->address,
                   second = t.programs->buffer(&A, t.programs->add(&A, o))->address;
    CHECK(second > first + 0x10000 && !good(t.run(&A, first + 0x10000)) && good(t.run(&A, second)));
    /* Status bits before the end are not taken away. */
    t.chip.reg[0x100 / 4 + VDEC_STATUS] = 1u << 2;
    CHECK(t.jobs.take_status() == 0 && t.chip.reg[0x100 / 4 + VDEC_STATUS] == 1u << 2);
    CHECK(t.jobs.acknowledge() == 0 && t.chip.reg[0x100 / 4 + VDEC_STATUS] == 0);
    t.programs->close(&A);
    CHECK(t.left == 1);
    CHECK(g_open == 0 && t.all_tables_free());
    for (int i = 0; i < 1100; ++i) { /* more programs than there are tables, one after the other */
        CHECK(t.programs->open(&A) == Programs::Opened::yes);
        t.programs->close(&A);
    }
}

static void test_nobody_reaches_another() {
    Bench t;
    CHECK(t.jobs.power_on(t.env) == nullptr);
    CHECK(t.programs->open(&A) == Programs::Opened::yes && t.programs->open(&B) == Programs::Opened::yes);
    Pieces a = memory(4), b = memory(4), b2 = memory(16);
    const uint32_t ha = t.programs->add(&A, a), hb = t.programs->add(&B, b), hb2 = t.programs->add(&B, b2);
    const uint32_t at = t.programs->buffer(&A, ha)->address, of_b2 = t.programs->buffer(&B, hb2)->address;
    CHECK(at == t.programs->buffer(&B, hb)->address); /* the same address, other memory */
    CHECK(good(t.run(&A, at)) && t.chip.reached == std::vector<uint64_t>{a.pa});
    CHECK(good(t.run(&B, at)) && t.chip.reached == std::vector<uint64_t>{b.pa});
    CHECK(good(t.run(&A, 0, at)) && t.chip.reached == std::vector<uint64_t>{a.pa});
    CHECK(!good(t.run(&A, of_b2)) && t.chip.reached.empty());
    CHECK(!t.programs->buffer(&A, hb) && !t.programs->remove(&A, hb) && !t.programs->buffer(&A, 0));
    CHECK(!t.programs->buffer(&A, Programs::kBuffers + 1) && !t.programs->buffer(nullptr, 2000));
    /* A job in the space that the memory unit has already does not set the table again, but nothing old is kept. */
    CHECK(good(t.run(&B, of_b2)));
    const int starts = t.chip.mmu[0].starts;
    CHECK(t.programs->remove(&B, hb2));
    CHECK(!good(t.run(&B, of_b2)) && t.chip.reached.empty() && t.chip.mmu[0].starts == starts);
    /* B goes, and C gets the tables that B had: the memory unit must not go on with what it knows of B. */
    t.programs->close(&B);
    static const char C = 0;
    CHECK(t.programs->open(&C) == Programs::Opened::yes);
    CHECK(!good(t.run(&C, at)) && t.chip.reached.empty());
    t.programs->close(&A);
    t.programs->close(&C);
    CHECK(g_open == 0 && t.all_tables_free());
}

static void test_a_job_that_hangs() {
    Bench t;
    CHECK(t.jobs.power_on(t.env) == nullptr);
    CHECK(t.programs->open(&A) == Programs::Opened::yes && t.programs->open(&B) == Programs::Opened::yes);
    Pieces a = memory(4), b = memory(4);
    const uint32_t at = t.programs->buffer(&A, t.programs->add(&A, a))->address;
    t.programs->add(&B, b);
    t.chip.never_ends = true;
    CHECK(t.run(&A, at) == 0 && t.chip.running);
    t.chip.never_ends = false;
    CHECK(t.jobs.restart(t.env) == nullptr && !t.chip.running && t.chip.power_cycles == 1);
    CHECK(good(t.run(&B, at)) && t.chip.reached == std::vector<uint64_t>{b.pa});

    /* The bus does not come to rest: the old job may still write, so nothing is given back. */
    t.chip.never_ends = t.chip.deaf_bus = true;
    CHECK(t.run(&A, at) == 0);
    CHECK(t.jobs.restart(t.env) != nullptr && t.jobs.broken() && !t.jobs.powered() && t.chip.running);
    const int open = g_open;
    t.programs->keep(&A);
    CHECK(g_open == open && !t.programs->client(&A) && g_held.count(a.pa));
    CHECK(t.jobs.power_on(t.env) != nullptr && t.jobs.broken()); /* it only tries the restart again */
    vdec_job job{};
    CHECK(t.jobs.begin(t.programs->table(*t.programs->client(&B)), job, t.env) == Jobs<Registers>::Began::no_power);
    /* Another program under the same name gets other memory. */
    CHECK(t.programs->open(&A) == Programs::Opened::yes);
    CHECK(t.programs->each(&A, [](const auto &) { return false; })); /* no buffers yet */
    /* It comes loose. */
    t.chip.never_ends = t.chip.deaf_bus = false;
    CHECK(t.jobs.power_on(t.env) == nullptr && !t.jobs.broken() && t.jobs.powered() && !t.chip.running);
    CHECK(good(t.run(&B, at)) && t.chip.reached == std::vector<uint64_t>{b.pa});
    CHECK(!good(t.run(&A, at)) && t.chip.reached.empty());
    t.programs->close(&A);
    t.programs->close(&B);
    CHECK(g_open == 1 && g_held.count(a.pa)); /* what was kept is kept */
    g_open = 0;
    g_held.clear();

    /* The memory unit does not answer. */
    Bench u;
    CHECK(u.jobs.power_on(u.env) == nullptr && u.programs->open(&A) == Programs::Opened::yes);
    u.chip.deaf_mmu = true;
    CHECK(u.jobs.begin(u.programs->table(*u.programs->client(&A)), job, u.env) ==
          Jobs<Registers>::Began::no_memory_unit);
    CHECK(u.chip.jobs == 0);
}

static void test_no_room() {
    Bench t;
    std::vector<char> names(Programs::kClients + 1);
    for (uint32_t i = 0; i < Programs::kClients; ++i)
        CHECK(t.programs->open(&names[i]) == Programs::Opened::yes);
    CHECK(t.programs->open(&names[Programs::kClients]) == Programs::Opened::too_many);
    Pieces m = memory(1);
    CHECK(t.programs->add(&names[Programs::kClients], m) == 0 && g_open == 0); /* not a client: given back */
    CHECK(t.programs->add(nullptr, m = memory(1)) == 0 && g_open == 0);
    CHECK(t.programs->add(&names[0], m = memory(4, 4, true)) == 0 && g_open == 0); /* a piece without an address */
    t.refuse = 1;
    CHECK(t.programs->add(&names[0], m = memory(4)) == 0 && g_open == 0 && t.second.empty());
    for (uint32_t i = 0; i < Programs::kBuffers; ++i)
        CHECK(t.programs->add(&names[i % 32], m = memory(1)) != 0);
    CHECK(t.programs->add(&names[0], m = memory(1)) == 0 && g_open == static_cast<int>(Programs::kBuffers));
    for (char &name : names)
        t.programs->close(&name);
    CHECK(g_open == 0 && t.second.empty() && t.all_tables_free());

    /* The addresses end before 0xf0000000: 14 of 256 MiB fit, and a small one behind them. */
    CHECK(t.programs->open(&A) == Programs::Opened::yes);
    int large = 0;
    while (large < 20 && t.programs->add(&A, m = memory(65536)) != 0)
        ++large;
    CHECK(large == 14 && g_open == 14);
    CHECK(t.programs->add(&A, m = memory(16)) != 0);
    t.programs->each(&A, [](const Programs::Buffer &b) {
        CHECK(b.address >= Programs::kFirstAddress && b.address + b.memory.bytes() < Programs::kAddressEnd);
        return true;
    });
    t.programs->close(&A);
    CHECK(g_open == 0 && t.all_tables_free());
}

/* Anything in any order, against a simple picture of what has to be there */
static void test_at_random(uint32_t seed) {
    std::mt19937 random(seed);
    Bench t;
    CHECK(t.jobs.power_on(t.env) == nullptr);
    char names[5];
    struct Known {
        uint32_t handle, address;
        Pieces memory;
    };
    std::map<int, std::vector<Known>> known;
    for (int step = 0; step < 3000; ++step) {
        const int n = static_cast<int>(random() % 5);
        const void *name = &names[n];
        const bool open = known.count(n) != 0;
        switch (random() % 8) {
        case 0:
            if (open && random() % 4 == 0) {
                t.programs->close(name);
                known.erase(n);
            } else if (!open) {
                CHECK(t.programs->open(name) == Programs::Opened::yes);
                known[n];
            }
            break;
        case 1:
        case 2: {
            if (!open || known[n].size() > 40) break;
            const uint32_t pieces = 1 + random() % 4;
            if (random() % 20 == 0) t.refuse = 1;
            const bool refused = t.refuse != 0;
            Pieces m = memory(pieces * (1 + random() % 300), pieces);
            const Pieces copy = m;
            const uint32_t handle = t.programs->add(name, m);
            CHECK((handle == 0) == refused);
            if (handle != 0) known[n].push_back({handle, t.programs->buffer(name, handle)->address, copy});
            break;
        }
        case 3:
            if (open && !known[n].empty()) {
                const size_t i = random() % known[n].size();
                CHECK(t.programs->remove(name, known[n][i].handle));
                known[n].erase(known[n].begin() + static_cast<long>(i));
            }
            break;
        default: {
            if (!open) break;
            /* mostly an address of its own, sometimes that of anybody, or any at all */
            const std::vector<Known> &of = known[random() % 3 && !known[n].empty() ? n : known.begin()->first];
            uint32_t va = of.empty() ? static_cast<uint32_t>(random()) : of[random() % of.size()].address;
            va += random() % 8 * 0x1000 + (random() % 2) * 0x80;
            if (va == 0) break;
            uint64_t want = 0;
            for (const Known &k : known[n])
                if (va >= k.address && va < k.address + k.memory.size) {
                    uint64_t bytes = 0;
                    CHECK(k.memory.piece((va - k.address) & ~0xfffu, want, bytes));
                }
            const uint32_t status = random() % 2 ? t.run(name, va) : t.run(name, 0, va);
            CHECK(good(status) == (want != 0));
            CHECK(t.chip.reached == (want ? std::vector<uint64_t>{want} : std::vector<uint64_t>{}));
            if (!good(status)) CHECK(t.jobs.restart(t.env) == nullptr);
        }
        }
        size_t buffers = 0;
        for (const auto &[who, list] : known)
            buffers += list.size();
        CHECK(static_cast<size_t>(g_open) == buffers && t.second.size() == buffers);
    }
    for (char &name : names)
        t.programs->close(&name);
    CHECK(g_open == 0 && g_held.empty() && t.second.empty() && t.all_tables_free());
}

int main() {
    test_a_job();
    test_nobody_reaches_another();
    test_a_job_that_hangs();
    test_no_room();
    for (uint32_t seed = 1; seed <= 12; ++seed)
        test_at_random(seed);
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
