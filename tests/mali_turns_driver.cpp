/* mali_turns.hpp: which group the GPU's firmware prefers. */
#include "mali_turns.hpp"

#include <cstdio>

int main() {
    using malum::mali::Turns;
    int failed = 0;
    const auto check = [&](bool ok, const char *what) {
        if (!ok) std::printf("FAIL %s\n", what), failed = 1;
    };
    Turns t;
    const auto valid = [&] {
        uint32_t seen = 0u;
        for (uint8_t p : t.priority)
            seen |= 1u << p;
        return seen == 0xff00u && t.priority[0] == Turns::kFirst;
    };
    constexpr uint32_t kMs = 1000u, kSlice = Turns::kSliceUs;
    check(valid() && t.next(0u, kSlice) == 0u && t.next(1u, kSlice) == 0u,
          "nobody, or only the desktop: no change");
    check(t.next(1u << 1, kSlice - 1u) == 0u && t.next(1u << 1, 1u) == 0xfeu &&
              t.priority[1] == Turns::kLast && t.priority[2] == 14u,
          "one that has used up its time goes to the back");
    check(t.next(1u << 1, kSlice) == 0u, "and stays there");
    /* All that are always at work are at the front for the same time, whatever the slots. */
    const auto front = [&](uint32_t busy) {
        uint32_t best = 0u;
        for (uint32_t slot = 1u; slot < 8u; ++slot)
            if ((busy >> slot & 1u) != 0u && (best == 0u || t.priority[slot] > t.priority[best])) best = slot;
        return best;
    };
    for (uint32_t busy = 2u; busy < 256u; busy += 2u) {
        uint32_t first[8] = {}, count = 0u;
        for (uint32_t slot = 1u; slot < 8u; ++slot)
            count += busy >> slot & 1u;
        t = {};
        for (uint32_t ms = 0; ms < 100u * count; ++ms) {
            const Turns before = t;
            ++first[front(busy)];
            const uint32_t changed = t.next(busy, kMs);
            check(valid(), "always different priorities, and the desktop first");
            for (uint32_t slot = 1u; slot < 8u; ++slot)
                check((before.priority[slot] != t.priority[slot]) == ((changed >> slot & 1u) != 0u),
                      "what changed is told");
        }
        for (uint32_t slot = 1u; slot < 8u; ++slot)
            check(first[slot] == ((busy >> slot & 1u) != 0u ? 100u : 0u), "equal turns");
    }
    /* A game that is always at work and a window with 2 ms of it, 60 times a second: the window mostly need not wait, and
     * never long. */
    for (uint32_t light = 1u; light < 8u; ++light) {
        const uint32_t heavy = light == 3u ? 5u : 3u;
        uint32_t left = 0u, waited = 0u, longest = 0u, late = 0u;
        t = {};
        for (uint32_t ms = 0; ms < 6000u; ++ms) {
            if (ms % 17u == 0u) left = 2u, waited = 0u;
            const uint32_t busy = 1u << heavy | (left != 0u ? 1u << light : 0u);
            if (left != 0u && front(busy) == light)
                --left;
            else if (left != 0u) {
                late += waited++ == 0u;
                if (waited > longest) longest = waited;
            }
            (void)t.next(busy, kMs);
        }
        check(longest <= 10u && late <= 75u, "little work seldom waits"); /* of 353 pictures */
    }
    if (!failed) std::puts("ok");
    return failed;
}
