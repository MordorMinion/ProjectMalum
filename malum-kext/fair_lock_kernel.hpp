#pragma once
/* fair_lock.hpp with XNU's locks. Not for interrupt context. */

#include "fair_lock.hpp"
#include "vma2_kpi.hpp"

namespace malum {

struct FairLockKernel {
    IOLock *lock_;
    bool init() noexcept { return (lock_ = kpi_IOLockAlloc()) != nullptr; }
    void lock() noexcept { kpi_IOLockLock(lock_); }
    void unlock() noexcept { kpi_IOLockUnlock(lock_); }
    void sleep(void *event) noexcept { (void)kpi_IOLockSleep(lock_, event, 0u); /* THREAD_UNINT */ }
    void wake(void *event) noexcept { kpi_IOLockWakeup(lock_, event, false); }
};
using FairLock = FairLockOf<FairLockKernel>;
using FairTurn = ScopedTurn<FairLock>;

} // namespace malum
