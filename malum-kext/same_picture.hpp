// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* WindowServer hands in 60 pictures a second also when nothing changes, and drawing the same one again took a sixth of a core.
 * This remembers what the last drawn one was made of. An IOSurface's seed counts who has written to it: each lock for
 * writing by a program, and the GPU's frames as the Metal plug-in tells them. Should something write without that, it is
 * late but not lost, as every eighth picture is drawn anyway. */
namespace malum::display {

struct Sight {
    const void *layer = nullptr;
    uint32_t layer_seed = 0u;
    const void *cursor = nullptr;
    uint32_t cursor_seed = 0u;
    int32_t x = 0, y = 0;             /* of the cursor */
    uint32_t width = 0u, height = 0u; /* of the output */
    bool operator==(const Sight &) const noexcept = default;
};

class SamePicture {
  public:
    static constexpr uint32_t kDrawEach = 8u;

    /* Whether what is on the screen can stay. False: draw it. */
    bool stays(const Sight &now) noexcept {
        if (known_ && now == last_ && ++kept_ < kDrawEach) return true;
        last_ = now;
        known_ = true;
        kept_ = 0u;
        return false;
    }
    void forget() noexcept { known_ = false; }

  private:
    Sight last_;
    uint32_t kept_ = 0u;
    bool known_ = false;
};

} // namespace malum::display
