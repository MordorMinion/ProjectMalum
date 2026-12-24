#pragma once
/* What the MCU firmware of a Mali with command streams and its driver share (Linux v6.12 panthor_fw.h) */

#include <stdint.h>

namespace malum::mali {

struct GlobalControl {
    uint32_t version, features, input, output, groups, group_stride, perfcnt_size, instr_features;
};
struct GlobalInput {
    uint32_t req, ack_irq_mask, doorbell_req, reserved, progress_timer, poweroff_timer;
    uint64_t core_mask;
};
struct GlobalOutput {
    uint32_t ack, reserved, doorbell_ack;
};
struct GroupControl {
    uint32_t features, input, output, suspend_size, protected_suspend_size, streams, stream_stride;
};
struct GroupInput {
    uint32_t req, ack_irq_mask, doorbell_req, cs_irq_ack, reserved1[4];
    uint64_t allow_compute, allow_fragment;
    uint32_t allow_other, endpoint_req, reserved2[2];
    uint64_t suspend, protected_suspend;
    uint32_t config, trace_config;
};
struct GroupOutput {
    uint32_t ack, reserved, doorbell_ack, cs_irq_req;
};
struct StreamControl {
    uint32_t features, input, output;
};
struct StreamInput {
    uint32_t req, config, reserved1, ack_irq_mask;
    uint64_t ring;
    uint32_t ring_size, reserved2;
    uint64_t heap_start, heap_end, ring_input, ring_output;
};
struct StreamOutput {
    uint32_t ack, reserved1[15];
    uint64_t command_pointer;
    uint32_t wait, resource;
    uint64_t wait_pointer;
    uint32_t wait_value, scoreboards, blocked_reason, wait_value_high, reserved2[6], fault, fatal;
    uint64_t fault_info, fatal_info;
    uint32_t reserved3[10], heap_vt_start, heap_vt_end, reserved4, heap_frag_end;
    uint64_t heap_address;
};
static_assert(__builtin_offsetof(GlobalInput, core_mask) == 0x18u &&
              __builtin_offsetof(GroupInput, suspend) == 0x40u);
static_assert(__builtin_offsetof(StreamInput, ring_output) == 0x38u &&
              __builtin_offsetof(StreamOutput, fault) == 0x80u &&
              __builtin_offsetof(StreamOutput, heap_address) == 0xd0u);

constexpr uint32_t kReqProgress = 1u << 1, kReqAlloc = 1u << 2, kReqPoweroff = 1u << 3, kReqPing = 1u << 8;
constexpr uint32_t kStateMask = 7u, kStateStart = 1u, kStateSuspend = 2u, kStateResume = 3u,
                   kReqEndpoints = 1u << 4, kReqStatus = 1u << 5;
constexpr uint32_t kStreamExtractEvent = 1u << 4, kStreamIdleSync = 1u << 8, kStreamIdleEmpty = 1u << 10;
constexpr uint32_t kStreamTilerOom = 1u << 26, kStreamFatal = 1u << 30, kStreamFault = 1u << 31;
constexpr uint32_t kStreamEvents = kStreamTilerOom | kStreamFault | kStreamFatal;

} // namespace malum::mali
