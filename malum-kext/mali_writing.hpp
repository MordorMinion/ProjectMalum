#pragma once
/* Which IOSurfaces the GPU still writes to, for who shows them. AppKit hands the surface of an OpenGL window to the
 * window server at once; with this the program does not have to wait until its picture is done, the window server's
 * drawing does (MALI_SURFACE_WRITING, MALI_SURFACE_WAIT). In the same way the window server hands over the picture of the
 * screen, and the display waits. The caller serializes the calls. */

#include <stdint.h>

namespace malum::mali {

struct Writing {
    static constexpr uint32_t kPlaces = 64u;
    static constexpr uint32_t kPerOwner = 16u; /* so that a few programs cannot take all places */
    struct Place {
        uintptr_t owner;
        uint32_t surface, count;
    } place[kPlaces];

    /* False: no place left, or it has too many already. */
    constexpr bool begin(uintptr_t owner, uint32_t surface) noexcept {
        Place *free = nullptr;
        uint32_t owned = 0u;
        for (Place &p : place) {
            if (p.count == 0u) {
                if (!free) free = &p;
                continue;
            }
            if (p.owner != owner) continue;
            if (p.surface == surface) return ++p.count != 0u;
            ++owned;
        }
        if (!free || owned >= kPerOwner) return false;
        *free = {owner, surface, 1u};
        return true;
    }
    /* False: that owner had not begun. */
    constexpr bool end(uintptr_t owner, uint32_t surface) noexcept {
        for (Place &p : place)
            if (p.count != 0u && p.owner == owner && p.surface == surface) return --p.count, true;
        return false;
    }
    constexpr bool any(const uint32_t *surfaces, uint32_t count) const noexcept {
        for (const Place &p : place)
            for (uint32_t i = 0; p.count != 0u && i < count; ++i)
                if (p.surface == surfaces[i]) return true;
        return false;
    }
    /* A program is gone. */
    constexpr void drop(uintptr_t owner) noexcept {
        for (Place &p : place)
            if (p.owner == owner) p = {};
    }
};

/* The surfaces that the display has shown last: the window server draws the screen into two or three by turns. */
struct Displayed {
    static constexpr uint32_t kKept = 8u;
    uint32_t surface[kKept]; /* 0: none */
    uint32_t next;

    constexpr bool has(uint32_t id) const noexcept {
        for (const uint32_t s : surface)
            if (id != 0u && s == id) return true;
        return false;
    }
    constexpr void add(uint32_t id) noexcept {
        if (!has(id)) surface[next++ % kKept] = id;
    }
};

} // namespace malum::mali
