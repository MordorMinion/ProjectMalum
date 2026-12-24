/* Runs malum-kext/page_map.hpp against a plain list of pages. Built and started by test_rk3588_apple_usb.py. */
#include "page_map.hpp"

#include <cstdio>
#include <random>
#include <vector>

namespace {

constexpr uint32_t kPages = 512u;

uint32_t first_fit(const std::vector<bool> &used, uint32_t count, uint32_t align) {
    for (uint32_t first = 0u; first + count <= kPages; first += align) {
        uint32_t n = 0u;
        while (n < count && !used[first + n])
            ++n;
        if (n == count) return first;
    }
    return malum::PageMap<kPages>::kNone;
}

} // namespace

int main() {
    malum::PageMap<kPages> map{};
    std::vector<bool> used(kPages);
    std::vector<std::pair<uint32_t, uint32_t>> held;
    std::mt19937 random(3u);
    unsigned full = 0u;
    for (uint32_t step = 0u; step < 40000u; ++step) {
        if (random() % 7u < 4u) {
            const uint32_t count = random() % 9u == 0u ? 1u + random() % 130u : 1u + random() % 6u;
            const uint32_t align = 1u << (random() % 5u);
            const uint32_t want = first_fit(used, count, align), got = map.take(count, align);
            if (got != want) {
                std::printf("step %u: %u pages at a multiple of %u: %u instead of %u\n", step, count, align,
                            got, want);
                return 1;
            }
            if (got == map.kNone) {
                ++full;
                continue;
            }
            for (uint32_t p = got; p < got + count; ++p)
                used[p] = true;
            held.emplace_back(got, count);
        } else if (!held.empty()) {
            const auto at = random() % held.size();
            map.give(held[at].first, held[at].second);
            for (uint32_t p = held[at].first; p < held[at].first + held[at].second; ++p)
                used[p] = false;
            held[at] = held.back();
            held.pop_back();
        }
    }
    if (map.take(0u, 1u) != map.kNone || map.take(kPages + 1u, 1u) != map.kNone || full == 0u) {
        std::printf("impossible sizes, or never full\n");
        return 1;
    }
    return 0;
}
