#pragma once
/* Mali-G610 (CSF) of the RK3588. The calls take the user client as `owner`; it only reaches what it made itself. */

#include <stdint.h>

#include "mali_uapi.h"
#include "vma2_kpi.hpp"

namespace malum::mali {

/* Clock and power for the GPU's registers (mali_supply_rk3588.cpp); part of start(). The supply voltage is the
 * bootloader's: up to 594 MHz need 675 mV, 702 and 750 MHz need 750 mV. */
bool supply_on(uint32_t mhz) noexcept;
/* RAM for buffers, which macOS must know as RAM but not manage (pack_rk3588.py --gpu-memory): `size` bytes from `base` on but
 * for `gap_size` bytes at `gap`, and when that is used up as much as `borrow` bytes of macOS's own. */
struct Memory {
    uint64_t base, size, gap, gap_size, borrow;
};
/* Start the GPU with the firmware that the bootloader put at `firmware`, 64 MiB of RAM below 0xe0000000 that nothing else
 * uses. */
bool start(uint64_t firmware, const Memory &memory, uint32_t mhz) noexcept;
/* Publish the service "MalumMali" (mali_service.cpp). */
bool register_service() noexcept;
/* Its client, for `newUserClient` of any service; kIOReturnUnsupported while the GPU does not run. */
IOReturn open_client(void *service, task_t task, void *security, uint32_t type, OSDictionary *properties,
                     IOUserClient **handler) noexcept;

IOReturn dev_query(mali_dev_info &info) noexcept;
IOReturn vm_create(uintptr_t owner, mali_vm &args) noexcept;
IOReturn vm_destroy(uintptr_t owner, uint32_t handle) noexcept;
IOReturn bo_create(uintptr_t owner, mali_bo &args) noexcept;
IOReturn bo_import(uintptr_t owner, const mali_bo_import &args, mali_bo &out) noexcept;
/* `size` bytes at `address` of the program that calls */
IOReturn bo_import_user(uintptr_t owner, const mali_bo_user &args, mali_bo &out) noexcept;
IOReturn bo_destroy(uintptr_t owner, uint32_t handle) noexcept;
IOReturn vm_bind(uintptr_t owner, const mali_vm_bind &args) noexcept;
/* privileged: it may have the slot with the highest priority, and keeps its slot */
IOReturn group_create(uintptr_t owner, const mali_group_create &args, bool privileged,
                      uint32_t &handle) noexcept;
IOReturn group_destroy(uintptr_t owner, uint32_t handle) noexcept;
IOReturn group_state(uintptr_t owner, uint32_t handle, uint32_t &fatal_queues) noexcept;
IOReturn group_submit(uintptr_t owner, const mali_group_submit &args, uint64_t &seqno) noexcept;
IOReturn heap_create(uintptr_t owner, const mali_heap_create &args, mali_heap &out) noexcept;
IOReturn heap_destroy(uintptr_t owner, uint32_t handle) noexcept;
IOMemoryDescriptor *retain_memory(uintptr_t owner, uint32_t type) noexcept;
void release_owner(uintptr_t owner) noexcept;

} // namespace malum::mali
