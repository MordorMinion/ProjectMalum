#pragma once
/* Clean-room RavynV3DAccelerator (IOService) + IOAccelV3DUserClient (IOUserClient). */

namespace ravyn::v3d_svc {

/* cpu_only: no V3D. Every GPU request fails, so the Metal plug-in draws with the CPU. */
bool register_service(bool cpu_only = false) noexcept;

}  // namespace ravyn::v3d_svc
