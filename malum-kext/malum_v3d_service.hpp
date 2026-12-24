#pragma once
/* Clean-room MalumV3DAccelerator (IOService) + IOAccelV3DUserClient (IOUserClient). */

namespace malum::v3d_svc {

/* cpu_only: no V3D. Every GPU request fails, so the Metal plug-in draws with the CPU. */
bool register_service(bool cpu_only = false) noexcept;

}  // namespace malum::v3d_svc
