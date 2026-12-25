#pragma once
#include "vma2_kpi.hpp"

/* The accelerator that Metal looks for on boards without a V3D. */

namespace malum::accel {

/* Publishes "MalumAccelerator", an IOAccelerator that names the Metal plug-in MalumGpudMetal. In WindowServer the
 * plug-in hands its drawing to malum_gpud, which uses the Mali or the CPU; other programs open the Mali themselves. gpu: the Mali runs; only the reported model depends on it. */
bool register_accelerator(bool gpu) noexcept;

/* The client for OpenGL's window surfaces (accel_surface.cpp): kIOAccelSurface2ClientType. The class is made before the
 * service, like its others. */
constexpr uint32_t kSurfaceClientType = 0x20u;
bool surface_client_ready() noexcept;
IOReturn open_surface_client(IOService *service, task_t task, void *security, uint32_t type,
                             OSDictionary *properties, IOUserClient **handler) noexcept;

} // namespace malum::accel
