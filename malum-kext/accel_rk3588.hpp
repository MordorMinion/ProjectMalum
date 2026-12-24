#pragma once
/* The accelerator that Metal looks for on boards without a V3D. */

namespace malum::accel {

/* Publishes "MalumAccelerator", an IOAccelerator that names the Metal plug-in MalumGpudMetal. In WindowServer the
 * plug-in hands its drawing to malum_gpud, which uses the Mali or the CPU; other programs open the Mali themselves. gpu: the Mali runs; only the reported model depends on it. */
bool register_accelerator(bool gpu) noexcept;

} // namespace malum::accel
