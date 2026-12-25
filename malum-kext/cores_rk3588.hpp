#pragma once
/* The Cortex-A55 cores of an RK3588, when the device tree has them after the four Cortex-A76: they work only while
 * those are busy (cores_policy.hpp). malum_slow_cores=0 leaves them out for good, 2 lets them work all the time. */

namespace malum::cores {

void start() noexcept;

} // namespace malum::cores
