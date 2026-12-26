#pragma once
/* Who comes first when several groups have work for the GPU. The firmware has a strict order: it goes on with a group only
 * while none with a higher priority can use the same cores, and may forget one of two with the same priority. So the order
 * changes (as Panthor's does in its ticks): whoever has worked at the front for its time goes to the back. A group that has
 * little to do is thus mostly ahead of one that is always at work. Slot 0 is the desktop's and stays first. */

#include <stdint.h>

namespace malum::mali {

struct Turns {
    static constexpr uint32_t kSlots = 8u, kFirst = 15u, kLast = kFirst - (kSlots - 1u);
    static constexpr uint32_t kSliceUs = 10000u;
    uint8_t priority[kSlots] = {15u, 14u, 13u, 12u, 11u, 10u, 9u, 8u}; /* of the firmware's slots */
    uint32_t spent_us[kSlots] = {};                                    /* at the front, since its last turn */

    /* `us` more have gone by; `busy` has a bit for each slot whose group has work. Returns the slots with a new priority. */
    constexpr uint32_t next(uint32_t busy, uint32_t us) noexcept {
        uint32_t front = 0u, changed = 0u;
        for (uint32_t slot = 1u; slot < kSlots; ++slot)
            if ((busy >> slot & 1u) != 0u && (front == 0u || priority[slot] > priority[front])) front = slot;
        if (front == 0u || (spent_us[front] += us) < kSliceUs) return 0u;
        spent_us[front] = 0u;
        if (priority[front] == kLast) return 0u;
        for (uint32_t slot = 1u; slot < kSlots; ++slot)
            if (priority[slot] < priority[front]) {
                ++priority[slot];
                changed |= 1u << slot;
            }
        priority[front] = kLast;
        return changed | 1u << front;
    }
};

} // namespace malum::mali
