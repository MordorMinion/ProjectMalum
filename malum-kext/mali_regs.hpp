#pragma once
/* Registers and page table bits of the Mali-G610, for mali_rk3588.cpp. Their origin is given there. */

#include <stdint.h>

namespace malum::mali {

constexpr uint32_t kGpuId = 0x0u, kMmuFeatures = 0x14u, kAsPresent = 0x18u, kIrqRaw = 0x20u,
                   kIrqClear = 0x24u, kIrqMask = 0x28u;
constexpr uint32_t kCommand = 0x30u, kFaultStatus = 0x3cu, kFaultAddress = 0x40u;
constexpr uint32_t kShaderPresent = 0x100u, kTilerPresent = 0x110u, kL2Present = 0x120u, kL2Ready = 0x160u;
constexpr uint32_t kL2PowerOn = 0x1a0u, kMcuControl = 0x700u, kMcuStatus = 0x704u;
constexpr uint32_t kJobIrqRaw = 0x1000u, kJobIrqClear = 0x1004u, kJobIrqMask = 0x1008u;
constexpr uint32_t kMmuIrqRaw = 0x2000u, kMmuIrqClear = 0x2004u, kMmuIrqMask = 0x2008u;
constexpr uint32_t kMaliG610 = 0xa867u, kSoftReset = 0x101u, kResetDone = 1u << 8, kJobGlobal = 1u << 31;

constexpr uint32_t doorbell(uint32_t id) noexcept {
    return 0x80000u + 0x10000u * id;
}
constexpr uint32_t as_reg(uint32_t as, uint32_t off) noexcept {
    return 0x2400u + (as << 6) + off;
}
constexpr uint32_t kAsTable = 0x0u, kAsMemAttr = 0x8u, kAsLock = 0x10u, kAsCommand = 0x18u, kAsFault = 0x1cu;
constexpr uint32_t kAsFaultAddress = 0x20u, kAsStatus = 0x28u, kAsConfig = 0x30u;
constexpr uint32_t kAsUpdate = 1u, kAsLockCmd = 2u, kAsUnlock = 3u;
constexpr uint32_t kFlushCaches =
    0x3304u; /* write back and forget: the L2 and the shader cores' load/store caches */
constexpr uint32_t kCachesFlushed = 1u << 17;

/* AArch64 stage 1 tables, 4 KiB granule, four levels. The GPU does not see the CPU's caches: index 0 is non-cached,
 * index 1 cached inside the GPU only. */
constexpr uint64_t kPteTable = 3u, kPteBlock = 1u, kPteUser = 1u << 6, kPteReadOnly = 1u << 7,
                   kPteAccessed = 1u << 10, kPteNotGlobal = 1u << 11;
constexpr uint64_t kPteOuter = 2u << 8, kPteInner = 3u << 8, kPteCached = 1u << 2, kPteNoExec = 1ULL << 54;
constexpr uint64_t kPteAddress = 0x0000fffffffff000ULL;
constexpr uint64_t kLeaf = kPteAccessed | kPteNotGlobal | kPteUser;
constexpr uint64_t kLeafData = kLeaf | kPteOuter | kPteNoExec;
constexpr uint64_t kLeafGpuCached = kLeaf | kPteInner | kPteCached | kPteNoExec;
constexpr uint64_t kMemAttr = 0x4c4c4c4c9c4c9f4cULL;

} // namespace malum::mali
