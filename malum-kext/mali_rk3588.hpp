#pragma once
/* Mali-G610 (CSF) of the RK3588: power, firmware, and the first jobs. */

#include <stdint.h>

namespace ravyn::mali {

/* Start the GPU with the firmware that the bootloader put at `memory`: 16 MiB of RAM below 4 GiB that nothing else
 * uses, of which the driver takes what the firmware leaves. True when a command stream and a shader have run. */
bool start(uint64_t memory) noexcept;

} // namespace ravyn::mali
