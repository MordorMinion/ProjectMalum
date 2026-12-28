/* cores_policy.hpp: when the slow cores are let in and sent away. */
#include "cores_policy.hpp"

#include <cstdio>

using malum::cores::Policy;
using malum::cores::Waiting;

namespace {
int g_failed;
void check(bool ok, const char *what) {
    if (!ok) std::printf("FAIL %s\n", what), g_failed = 1;
}
/* Periods until the answer changes, at most `limit` */
unsigned until_change(Policy &p, unsigned fast_idle, unsigned slow_idle, unsigned limit,
                      bool waiting = true) {
    const bool before = p.slow;
    for (unsigned i = 1; i <= limit; ++i)
        if (p.step(4u, fast_idle, 3u, slow_idle, waiting) != before) return i;
    return 0;
}
} // namespace

int main() {
    Policy p{};
    check(until_change(p, 1000u, 3000u, 1000u) == 0, "three busy tasks do not need them");
    check(until_change(p, 200u, 3000u, 1000u) == 0, "nor do four with a little time left");
    check(until_change(p, 0u, 3000u, 1000u, false) == 0, "nor do four that nobody waits behind");
    check(until_change(p, 0u, 3000u, 100u) == 3u && p.slow, "busy for three periods lets them in");
    check(until_change(p, 0u, 0u, 1000u) == 0, "they stay while they have work");
    check(until_change(p, 100u, 2500u, 1000u) == 0, "also with one more task than fast cores");
    check(until_change(p, 0u, 2900u, 100u) == 4u && !p.slow, "with only four tasks they go");
    check(until_change(p, 0u, 3000u, 100u) == 19u + 3u && p.slow, "and rest before they come again");
    check(until_change(p, 3900u, 2000u, 100u) == 4u && !p.slow, "work that fits on the fast cores goes back");
    Policy q{};
    for (unsigned i = 0; i < 200; ++i)
        check(!q.step(4u, i % 3u ? 0u : 500u, 3u, 3000u, true), "short bursts do not let them in");
    Waiting w{};
    for (unsigned i = 1; i <= 10u; ++i)
        check(w.step(1u, 0u) == (i >= 5u), "a group in the foreground counts after five looks");
    check(!w.step(0u, 0u) && w.step(1u, 0u), "a look that finds none does not start the time anew");
    w = {};
    for (unsigned i = 1; i <= 10u; ++i)
        check(w.step(0u, 1u) == (i == 10u), "a group in the background counts after ten");
    w = {};
    for (unsigned i = 0; i < 200u; ++i)
        check(!w.step(i % 8u < 3u, i % 5u < 2u ? 3u : 0u), "three looks in a row now and then never count");
    if (!g_failed) std::puts("ok");
    return g_failed;
}
