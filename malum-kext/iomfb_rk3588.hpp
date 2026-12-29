#pragma once
/* The RK3588's HDMI output as a native macOS display: an IOMobileFramebufferLegacy subclass. Until 2026-12-17 this was
 * also the Raspberry Pi 5's driver, which now has its own in display_bcm2712.cpp.
 *
 * Apple's IOMobileFramebufferLegacy implements the whole WindowServer protocol (IOMobileFramebufferUserClient,
 * swap queueing, notifications, power). A concrete display driver only supplies the hardware hooks, the way
 * Apple's own AppleParavirtDisplay does for virtual Macs: publish the display's attributes, take each queued
 * swap, put its surfaces on screen, and report completion. This file is that driver for the
 * display's scanout buffer: layer 0 (WindowServer's composited frame) is shown where it is, except for the rows of layer 1
 * (the hardware cursor plane), or copied to the scanout buffer as a whole if that is not possible. The cursor is blended
 * into the copy. One picture per HDMI vertical sync. */

#include "display_colors.hpp"
#include <stdint.h>

namespace malum {
struct IOService;
struct IOLock;
} // namespace malum

namespace malum::display::iomfb {

struct Scanout {
    uint8_t *pixels; /* kernel mapping of the HDMI scanout buffer (BGRA8888, alpha ignored) */
    uint32_t width;
    uint32_t height;
    uint32_t stride;      /* bytes per row */
    uint32_t frame_bytes; /* stride * height, or more with resize */
    bool double_buffered; /* a second frame follows the first; flip() selects which one scans out */
    void (*flip)(uint32_t index) noexcept;
    /* The display controller scales the picture to the monitor: from the next flip() on it has this size. Sets `stride`, in
     * bytes. False: it cannot. Null: it never can. Frames are frame_bytes apart in any case. */
    bool (*resize)(uint32_t width, uint32_t height, uint32_t &stride) noexcept;
    /* The next picture in frame `index` consists of these pages from `offset` on, until they are set again. Whole pages of
     * 4 KB; a frame has its own at first, and `pa` = 0 gives them back to it. False: it cannot. Null: it never can. */
    bool (*pages)(uint32_t index, uint32_t offset, uint64_t pa, uint32_t size) noexcept;
    void (*pages_set)() noexcept; /* after the last pages(), before flip() */
    /* Everything on the display gets these colours from the next frame on, without a new picture. Null: it cannot. Called with
     * `lock` held, as flip() is. */
    void (*colors)(const colors::Colors &colors) noexcept;
    /* blocks until the next vertical blank; null: pace by the clock */
    bool (*wait_vsync)() noexcept;
    /* null: the output stays on */
    bool (*blank)(bool blank) noexcept;
    IOLock *lock;         /* serialises scanout writes with the rest of the display code */
    uint32_t refresh_mhz; /* vertical refresh in millihertz (60000 for 60 Hz) */
    uint32_t width_cm, height_cm;
    const char *manufacturer; /* EDID PNP id, e.g. "SHP" */
    const char *product_name; /* EDID monitor name, may be empty */
    const uint8_t *edid;      /* 128-byte EDID base block, or null */
    bool hidpi_modes;         /* malum_hidpi=1: publish multi-mode TimingElements & 2x HiDPI scaling */
    bool connected_at_boot;   /* false when malum_hotplug=1 and headless at boot */
    bool virtual_display;     /* true for virtual 1080p RAM desktop (clock-paced vsync) */
    bool threaded; /* draw swaps in a thread and join waiting ones; only tried with display_rk3588.cpp */
};

/* Create and attach the framebuffer service under `provider`, then start it on its own thread (start waits for
 * IOSurfaceRoot). Returns the service, or null if it could not be created. */
IOService *start(IOService *provider, const Scanout &scanout) noexcept;

/* Hot-plug support: switch active scanout buffer/EDID, republish DisplayAttributes/TimingElements,
 * and notify WindowServer via IOMobileFramebufferLegacy::hotPlug_notify. */
void reconfigure(const Scanout &scanout, bool connected) noexcept;
void set_connected(bool connected) noexcept;

/* The display controller can read WindowServer's pictures where they are, if they are in BGRA. */
bool shows_directly() noexcept;

} // namespace malum::display::iomfb
