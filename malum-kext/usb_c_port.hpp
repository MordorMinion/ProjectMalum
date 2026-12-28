// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* A USB-C port that is only a host with 5 V, seen through an FUSB302: what is plugged in, which way round, and the 5 V.
 *
 * The chip looks for a device by itself: it offers a current at both CC pins and stops at the one where a device's resistor
 * (Rd, 5.1 kOhm) pulls it down. Which of the two pins that is tells how the plug is turned. The 5 V may only be there while a
 * device is. No power delivery messages are sent, so a device gets 5 V and what USB allows it to take.
 *
 * Registers: onsemi's FUSB302B, not compared with its data sheet yet (docs/rk3588/licensing.md). Times: USB Type-C specification 2.x, 4.11.2 (tCCDebounce 100 to 200 ms). */
namespace malum::usb_c {

constexpr uint8_t kAddress = 0x22u;
constexpr uint32_t kPollMs = 100u; /* step() is for once in this time */

namespace reg {
constexpr uint8_t kDevice = 0x01u, kSwitches0 = 0x02u, kMeasure = 0x04u, kControl0 = 0x06u, kControl2 = 0x08u;
constexpr uint8_t kPower = 0x0bu, kReset = 0x0cu, kStatus1a = 0x3du, kStatus0 = 0x40u;
} // namespace reg
constexpr uint8_t kPullUps = 3u << 6, kMeasure1 = 1u << 2, kMeasure2 = 1u << 3,
                  kPullDown1 = 1u;         /* Switches0 */
constexpr uint8_t kOpenAbove = 0x26u;      /* Measure: 38 steps of 42 mV, 1.6 V: more is an open pin */
constexpr uint8_t kDefaultCurrent = 0x24u; /* Control0: what USB allows at least; no interrupts */
constexpr uint8_t kLook = 0x27u; /* Control2: look for a device, and only for Rd, not for a cable's own Ra */
constexpr uint8_t kVbus = 1u << 7, kOpen = 1u << 5, kLevel = 3u; /* Status0 */

enum class State : uint8_t { looking, settling, attached, refused, draining };

/* `Io`: bool read(reg, value &), bool write(reg, value), void pause() of some milliseconds, void supply(bool on), and
 * void turn(bool flipped) for the lanes of the USB 3 transceiver, only called while the 5 V are off */
template <typename Io> class Port {
  public:
    explicit constexpr Port(Io &io) noexcept : io_(io) {}

    State state() const noexcept { return state_; }
    bool flipped() const noexcept { return flipped_; }
    bool failed() const noexcept { return failed_; }

    /* False: this is no FUSB302. Else it has begun to look. */
    bool start() noexcept {
        io_.supply(false);
        if (!known()) return false;
        reset();
        look();
        return !failed_;
    }

    /* The chip's own resistor at CC 1 must look like a device to it, and nothing at the pin like nothing. Before start(). */
    bool check(uint8_t &with, uint8_t &without) noexcept {
        with = without = 0u;
        if (!known()) return false;
        reset();
        basics();
        write(reg::kSwitches0, kPullUps | kPullDown1 | kMeasure1);
        io_.pause();
        read(reg::kStatus0, with);
        write(reg::kSwitches0, kPullUps | kMeasure1);
        for (uint32_t i = 0; i < 20u && (without & kOpen) == 0u; ++i) { /* 5 ms are not enough for it */
            io_.pause();
            read(reg::kStatus0, without);
        }
        return !failed_ && device_at(with) && (without & kOpen) != 0u;
    }

    /* Returns whether the state is another one now. */
    bool step() noexcept {
        const State before = state_;
        uint8_t is = 0u;
        failed_ = false;
        read(state_ == State::looking ? reg::kStatus1a : reg::kStatus0, is);
        if (failed_) {
            /* Nobody knows what is there. */
            if (++silent_ == 10u && state_ != State::looking) leave();
            return state_ != before;
        }
        silent_ = 0u;
        ++steps_;
        switch (state_) {
        case State::looking:
            if (const uint32_t found = is >> 3 & 7u; found == 1u || found == 2u) {
                flipped_ = found == 2u;
                write(reg::kControl2, 0u);
                write(reg::kSwitches0, kPullUps | (flipped_ ? kMeasure2 : kMeasure1));
                enter(State::settling);
            } else if (found != 0u) {
                look();
            }
            break;
        case State::settling: /* the plug may still be on its way in */
            if (!device_at(is)) {
                look();
            } else if (steps_ == 2u) {
                io_.turn(flipped_);
                io_.supply(true);
                enter(State::attached);
            }
            break;
        case State::attached:
            if (gone(is)) {
                leave();
            } else if ((is & kVbus) == 0u &&
                       steps_ >= 3u) { /* no 5 V: too much is drawn, or there is no switch */
                io_.supply(false);
                enter(State::refused);
            }
            break;
        case State::refused: /* until it is pulled out */
            if (gone(is)) leave();
            break;
        case State::draining: /* the next one must not find the 5 V of the last one */
            if ((is & kVbus) == 0u || steps_ >= 10u) look();
            break;
        }
        return state_ != before;
    }

  private:
    /* Never with 5 V of somebody else at the port */
    static constexpr bool device_at(uint8_t status) noexcept {
        return (status & (kOpen | kVbus)) == 0u && (status & kLevel) != 0u;
    }
    /* Two times in a row, as the pin also moves when a device begins to draw current */
    bool gone(uint8_t status) noexcept {
        open_ = (status & kOpen) != 0u ? open_ + 1u : 0u;
        return open_ >= 2u;
    }
    void enter(State state) noexcept {
        state_ = state;
        steps_ = open_ = 0u;
    }
    bool known() noexcept {
        uint8_t device = 0u;
        bool answers = false;
        /* The first transfer may find it in the middle of a byte, from a start or stop that was none. */
        for (uint32_t i = 0; i < 3u && !answers; ++i)
            answers = io_.read(reg::kDevice, device);
        return answers && (device >> 4 == 8u || device >> 4 == 9u);
    }
    void reset() noexcept {
        (void)io_.write(reg::kReset, 1u); /* which it does not acknowledge */
        failed_ = false;
        io_.pause();
    }
    void basics() noexcept {
        write(reg::kPower, 0xfu); /* all of it on */
        write(reg::kControl0, kDefaultCurrent);
        write(reg::kMeasure, kOpenAbove);
    }
    void look() noexcept {
        basics();
        write(reg::kControl2, 0u);
        write(reg::kSwitches0, 0u);
        write(reg::kControl2, kLook);
        enter(State::looking);
    }
    void leave() noexcept {
        io_.supply(false);
        enter(State::draining);
    }
    void read(uint8_t r, uint8_t &value) noexcept { failed_ = !io_.read(r, value) || failed_; }
    void write(uint8_t r, uint8_t value) noexcept { failed_ = !io_.write(r, value) || failed_; }

    Io &io_;
    State state_ = State::looking;
    bool flipped_ = false, failed_ = false;
    uint32_t steps_ = 0u, open_ = 0u, silent_ = 0u;
};

} // namespace malum::usb_c
