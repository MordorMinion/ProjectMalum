// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* One of the RK3588's I2C controllers, used without interrupts, for a few bytes now and then. Its clock, pins and registers
 * are the caller's. Registers and the order of the steps: Linux v6.18, i2c-rk3x.c. */
namespace malum::i2c {

/* `Regs`: rd32(offset), wr32(offset, value); `Delay`: a function of microseconds */
template <typename Regs, void (*Delay)(uint32_t)> class Master {
  public:
    Regs regs;

    /* 200 MHz is the clock that the controllers start with. */
    void set_speed(uint32_t khz) noexcept {
        const uint32_t each = 200000u / 16u / khz - 1u;
        regs.wr32(kClkdiv, each << 16 | each);
    }
    bool write(uint8_t device, uint8_t reg, uint8_t value) noexcept {
        return transfer(0u, kSent, [&]() noexcept {
            regs.wr32(kSendData, static_cast<uint32_t>(device) << 1 | static_cast<uint32_t>(reg) << 8 |
                                     static_cast<uint32_t>(value) << 16);
            regs.wr32(kSendCount, 3u);
        });
    }
    bool read(uint8_t device, uint8_t reg, uint8_t &value) noexcept {
        regs.wr32(kReadDevice, 1u << 24 | static_cast<uint32_t>(device) << 1 | 1u);
        regs.wr32(kReadRegister, 1u << 24 | reg);
        const bool ok = transfer(kConSendRead | kConLastByte, kReceived,
                                 [&]() noexcept { regs.wr32(kReceiveCount, 1u); });
        value = static_cast<uint8_t>(regs.rd32(kReceiveData));
        return ok;
    }

  private:
    static constexpr uint32_t kCon = 0x00u, kClkdiv = 0x04u, kReadDevice = 0x08u, kReadRegister = 0x0cu;
    static constexpr uint32_t kSendCount = 0x10u, kReceiveCount = 0x14u, kIntEnable = 0x18u, kPending = 0x1cu;
    static constexpr uint32_t kSendData = 0x100u, kReceiveData = 0x200u;
    static constexpr uint32_t kConEnable = 1u, kConSendRead = 1u << 1, kConStart = 1u << 3,
                              kConStop = 1u << 4;
    static constexpr uint32_t kConNakStops = 1u << 6;
    /* Tells the device that it was the last byte. Else it holds the bus with the first bit of the next one. */
    static constexpr uint32_t kConLastByte = 1u << 5;
    static constexpr uint32_t kSent = 1u << 2, kReceived = 1u << 3, kStarted = 1u << 4, kStopped = 1u << 5;
    static constexpr uint32_t kNak = 1u << 6;

    bool wait(uint32_t what) noexcept {
        for (uint32_t i = 0; i < 400u; ++i) {
            const uint32_t pending = regs.rd32(kPending);
            if (pending & kNak) break;
            if (pending & what) {
                regs.wr32(kPending, what);
                return true;
            }
            Delay(5u);
        }
        return false;
    }
    /* One transfer in the controller's `mode`, which `begin` sets going after the start condition. */
    template <typename Begin> bool transfer(uint32_t mode, uint32_t done, Begin begin) noexcept {
        const uint32_t con = kConEnable | mode | kConNakStops;
        regs.wr32(kIntEnable, 0u);
        regs.wr32(kPending, 0x7fu);
        regs.wr32(kCon, con | kConStart);
        bool ok = wait(kStarted);
        if (ok) {
            regs.wr32(kCon, con);
            begin();
            ok = wait(done);
        }
        regs.wr32(kCon, con | kConStop);
        regs.wr32(kPending, kNak);
        ok = wait(kStopped) && ok;
        regs.wr32(kCon, 0u);
        return ok;
    }
};

} // namespace malum::i2c
