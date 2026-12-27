/* mali_writing.hpp: the surfaces that the GPU writes to. */
#include "mali_writing.hpp"

#include <cstdio>

int main() {
    int failed = 0;
    const auto check = [&](bool ok, const char *what) {
        if (!ok) std::printf("FAIL %s\n", what), failed = 1;
    };
    static malum::mali::Writing w{};
    const uint32_t five[] = {5u}, more[] = {9u, 8u, 5u};
    check(!w.any(five, 1u), "nothing at first");
    check(!w.end(1u, 5u), "no end without a beginning");
    check(w.begin(1u, 5u) && w.begin(1u, 5u) && w.begin(2u, 5u), "twice, and by two programs");
    check(w.any(more, 3u) && !w.any(more, 2u), "found among others");
    check(w.end(1u, 5u) && w.any(five, 1u) && w.end(1u, 5u) && !w.end(1u, 5u), "each beginning has one end");
    check(w.any(five, 1u), "the other program still writes");
    w.drop(2u);
    check(!w.any(five, 1u), "until it is gone");
    uint32_t taken = 0;
    for (uint32_t i = 1; i <= 100u; ++i)
        taken += w.begin(3u, i);
    check(taken == malum::mali::Writing::kPerOwner, "a program has a limit");
    check(w.begin(3u, 1u) && w.begin(4u, 1u), "its own again, and another program's");
    w.drop(3u);
    check(w.any((const uint32_t[]){1u}, 1u) && !w.any((const uint32_t[]){2u}, 1u),
          "only one program is dropped");
    taken = 1;
    for (uint32_t owner = 10; owner < 40u; ++owner)
        for (uint32_t i = 1; i <= 16u; ++i)
            taken += w.begin(owner, i);
    check(taken == malum::mali::Writing::kPlaces, "the table has an end");
    malum::mali::Displayed d{};
    check(!d.has(0u) && !d.has(5u), "no surface on the display at first");
    for (uint32_t i = 0; i < 100u; ++i)
        d.add(5u + i % 3u);
    check(d.has(5u) && d.has(6u) && d.has(7u) && d.next == 3u, "three by turns are kept once each");
    for (uint32_t i = 20; i < 28u; ++i)
        d.add(i);
    check(!d.has(5u) && d.has(20u) && d.has(27u) && !d.has(0u), "the last eight");
    if (!failed) std::puts("ok");
    return failed;
}
