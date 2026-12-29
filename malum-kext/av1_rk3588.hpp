#pragma once
/* The RK3588's AV1 decoder, VeriSilicon's VC9000D, which Rockchip calls VDPU981. Its clients and their buffers are those of the other
 * decoder (vdec_rk3588.cpp); its IOMMU reads tables of another form (VeriSiliconEntries in vdec_mmu.hpp). */

#include <stdint.h>

namespace malum::av1 {

/* Power, clocks and the interrupt, once. `list`: a page for the IOMMU, below 4 GiB as all of its tables. False: there is no such
 * decoder, or it does not start. */
bool start(volatile uint32_t *list, uint64_t list_pa) noexcept;
/* False: after a job that went wrong it does not stop, so it may still write to the memory of that job. It is tried again each time. */
bool quiet() noexcept;
uint32_t hardware() noexcept; /* its register 0, after start() */
uint32_t mhz() noexcept;

/* One picture: `count` registers for the decoder, with addresses of the space whose directory is at `directory` in memory. Returns
 * when it is done; `status` is register 1 then. False: it did not end; then see quiet(). One call at a time. */
bool run(uint64_t directory, const uint32_t *registers, uint32_t count, uint32_t &status) noexcept;

} // namespace malum::av1
