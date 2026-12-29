#pragma once
/* A lock for work that takes milliseconds: whoever came first is next. The kernel's own locks are not like that. A thread that lets one go
 * and wants it again at once mostly gets it before another has woken up, and with four programs that decode films one waited for the
 * decoder for more than 400 ms.
 *
 * Kernel has init(), lock(), unlock(), sleep(event), which lets the lock go meanwhile, and wake(event): fair_lock_kernel.hpp, or
 * tests/fair_lock_driver.cpp. */

#include <stdint.h>

namespace malum {

template <class Kernel> class FairLockOf {
  public:
    bool init() noexcept { return kernel_.init(); }
    void lock() noexcept {
        kernel_.lock();
        const uint32_t mine = next_++;
        while (now_ != mine)
            kernel_.sleep(&now_);
        kernel_.unlock();
    }
    void unlock() noexcept {
        kernel_.lock();
        ++now_;
        kernel_.wake(&now_);
        kernel_.unlock();
    }
    Kernel &kernel() noexcept { return kernel_; }

  private:
    Kernel kernel_{};
    uint32_t next_ = 0u, now_ = 0u; /* tickets */
};

template <class Lock> class ScopedTurn {
  public:
    explicit ScopedTurn(Lock &lock) noexcept : lock_(lock) { lock_.lock(); }
    ~ScopedTurn() noexcept { lock_.unlock(); }
    ScopedTurn(const ScopedTurn &) = delete;
    ScopedTurn &operator=(const ScopedTurn &) = delete;

  private:
    Lock &lock_;
};

} // namespace malum
