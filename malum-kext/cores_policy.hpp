#pragma once
/* When the slow cores of a chip with two kinds of them may work: only while the fast ones have no time left.
 *
 * This kernel's scheduler takes all cores for equal. With three Cortex-A55 beside four Cortex-A76, one of three
 * short tasks landed on an A55 and took four times as long, also with nothing else to do. So the slow cores are
 * out of the scheduler's sight ("not recommended") until threads have been waiting for the fast ones for a while,
 * and again as soon as the work would fit on those. Fast cores that are only busy are no reason: four threads on
 * four of them gain nothing from more cores, and one would end up on a slow one now and then. */

#include <stdint.h>

namespace malum::cores {

inline constexpr uint32_t kPeriodMs = 50u;
inline constexpr uint32_t kBusyIdle =
    30u; /* permille: idle less than this, the fast cores have no time left */
inline constexpr uint32_t kBusyPeriods = 3u;
inline constexpr uint32_t kSpare = 200u; /* permille of a core that may be left over when all goes back */
inline constexpr uint32_t kFitsPeriods = 4u;
inline constexpr uint32_t kRestPeriods = 20u; /* before the slow cores are tried again */

/* How many more looks have to find work waiting than none */
inline constexpr uint32_t kForegroundLooks = 5u, kBackgroundLooks = 10u;

/* Do threads wait for a core that are worth the slow ones? The scheduler counts groups of threads, mostly one for each
 * program, however many of them wait. Beside four busy threads small services of macOS come and go: a look finds one of them
 * waiting in 14 to 29 % of all cases, and one of the four in 10, some looks in a row when a program starts. With eight
 * threads it is 96 %. So it has to be most of the time, and longer in the background, where nobody waits for the result. */
struct Waiting {
    uint32_t foreground_for, background_for;

    static constexpr bool most(uint32_t &looks, bool waits, uint32_t limit) noexcept {
        if (waits)
            looks += looks != limit;
        else
            looks -= looks != 0u;
        return looks == limit;
    }
    constexpr bool step(uint32_t foreground, uint32_t background) noexcept {
        const bool ahead = most(foreground_for, foreground != 0u, kForegroundLooks);
        return most(background_for, background != 0u, kBackgroundLooks) || ahead;
    }
};

struct Policy {
    uint32_t streak;
    uint32_t rest;
    bool slow;

    /* Permille of a core's time that all fast and all slow cores were idle in the last period, added up, and
     * whether a thread waits for a core now. Returns whether the slow cores may work in the next period. */
    constexpr bool step(uint32_t fast, uint32_t fast_idle, uint32_t slow_cores, uint32_t slow_idle,
                        bool waiting) noexcept {
        const uint32_t slow_time = slow_cores * 1000u;
        const uint32_t slow_busy = slow_time - (slow_idle < slow_time ? slow_idle : slow_time);
        if (rest) --rest;
        const bool change =
            slow ? slow_busy <= fast_idle + kSpare : waiting && fast_idle < fast * kBusyIdle && !rest;
        streak = change ? streak + 1u : 0u;
        if (streak < (slow ? kFitsPeriods : kBusyPeriods)) return slow;
        streak = 0u;
        if (slow) rest = kRestPeriods;
        return slow = !slow;
    }
};

} // namespace malum::cores
