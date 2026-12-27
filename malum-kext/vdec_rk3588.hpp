#pragma once
/* The RK3588's video decoder (vdec_uapi.h). */

#include "vma2_kpi.hpp"

namespace malum::vdec {

/* Make the decoder ready for clients, with the boot-arg malum_vdec=1. It gets power with the first. */
bool start() noexcept;

/* The accelerator service's newUserClient() for VDEC_CLIENT_TYPE. */
IOReturn open_client(void *service, task_t task, void *security, uint32_t type, OSDictionary *properties,
                     IOUserClient **handler) noexcept;

} // namespace malum::vdec
