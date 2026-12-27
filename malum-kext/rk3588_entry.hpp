#pragma once
/* Drivers for RK3588 boards, for build_malum_kext.py --nvme-only (MALUM_NVME_ONLY). */

namespace malum::rk3588 {

/* Starts the NVMe, RTL8125, USB, display and Mali drivers on controllers that the bootloader configured, each at the
 * address in its boot-arg: malum_nvme_bar, malum_eth_bar, malum_eth_bar2, malum_xhci_bar, malum_xhci_bar2, malum_vop
 * and malum_mali_mem. */
void start_drivers() noexcept;
/* Once macOS has found its root device */
void root_found() noexcept;
/* Before that, when the kernel sets its calendar: the clock that starts with malum_epoch */
void start_clock() noexcept;

} // namespace malum::rk3588
