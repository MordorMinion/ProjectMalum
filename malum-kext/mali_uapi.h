/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Calls of the RK3588 Mali-G610 driver (mali_rk3588.cpp, service "MalumMali"), shared with the libdrm stand-in that Mesa
 * is linked against. It is Linux' Panthor interface (panthor_drm.h) cut into calls without user pointers, after
 * mali_uapi.h of https://github.com/Ken-u/Mali at 7167b67. Every call is an IOConnectCallStructMethod.
 *
 * IOConnectMapMemory64 types: a buffer's handle maps the buffer; MALI_MAP_SYNC | group maps that group's job counters,
 * read-only: queue q's job n is done when the 64-bit word 2 * q is at least n.
 * IOKit takes the cache mode from the caller's options and drops the driver's: ask for kIOMapWriteCombineCache, or for
 * kIOMapCopybackCache and clean and invalidate the CPU's caches yourself. */
#ifndef MALUM_MALI_UAPI_H
#define MALUM_MALI_UAPI_H

#include <stdint.h>

#define MALI_SERVICE "MalumMali"
/* Sandboxed programs may open clients of IOAccelerator services, and by class names like this one: they ask the service
 * that Metal has found, with this type. */
#define MALI_ACCELERATOR "MalumAccelerator"
#define MALI_CLIENT_CLASS "IOAccelMaliUserClient"
#define MALI_CLIENT_TYPE 0x4d616c69u /* 'Mali' */
#define MALI_MAP_SYNC 0x80000000u
#define MALI_MAX_QUEUES 4

enum mali_selector {
    MALI_DEV_QUERY = 0, /* out: mali_dev_info */
    MALI_VM_CREATE,     /* in and out: mali_vm */
    MALI_VM_DESTROY,    /* in: mali_handle */
    MALI_BO_CREATE,     /* in and out: mali_bo */
    MALI_BO_DESTROY,    /* in: mali_handle; the memory is kept while an address space maps it */
    MALI_VM_BIND,       /* in: mali_vm_bind */
    MALI_GROUP_CREATE,  /* in: mali_group_create, out: mali_handle */
    MALI_GROUP_DESTROY, /* in: mali_handle */
    MALI_GROUP_SUBMIT,  /* in: mali_group_submit, out: mali_group_job; kIOReturnBusy while the ring is full */
    MALI_GROUP_STATE,   /* in: mali_handle, out: mali_group_state */
    MALI_HEAP_CREATE,   /* in: mali_heap_create, out: mali_heap */
    MALI_HEAP_DESTROY,  /* in: mali_handle */
    MALI_BO_IMPORT,     /* in: mali_bo_import, out: mali_bo; mapped once and as a whole */
    MALI_BO_USER,       /* in: mali_bo_user, out: mali_bo; likewise */
    MALI_SURFACE_WRITING, /* in: mali_surface_writing: the program's GPU work begins or ends to write to a surface */
    MALI_SURFACE_WAIT, /* in: mali_surface_wait: until nobody writes to these; kIOReturnTimeout */
    MALI_SELECTOR_COUNT
};

struct mali_handle {
    uint32_t handle, pad;
};

/* drm_panthor_gpu_info and drm_panthor_csif_info */
struct mali_dev_info {
    uint32_t gpu_id, gpu_rev, csf_id, l2_features, tiler_features, mem_features, mmu_features,
        thread_features;
    uint32_t max_threads, thread_max_workgroup_size, thread_max_barrier_size, coherency_features;
    uint32_t texture_features[4];
    uint32_t as_present, core_features;
    uint64_t shader_present, l2_present, tiler_present;
    uint64_t memory; /* bytes that buffers can have together, macOS's that may be borrowed included */
    uint32_t csg_slot_count, cs_slot_count, cs_reg_count, scoreboard_slot_count, unpreserved_cs_reg_count,
        fw_version;
};

struct mali_vm {
    uint32_t handle, pad;
    uint64_t user_va_range; /* the client maps below this address, the driver above */
};

enum { MALI_BO_CACHED = 1 }; /* the program will map it cached and look after the caches */
struct mali_bo {
    uint32_t handle, flags;
    uint64_t size;
};

/* An IOSurface that the process `pid` made or uses, by its number (IOSurfaceGetID) */
struct mali_bo_import {
    uint32_t surface, pid;
};

/* Whole pages of the caller's own memory. They stay in place while the buffer exists. The GPU does not see the CPU's caches:
 * clean and invalidate them before and after its jobs. */
struct mali_bo_user {
    uint64_t address, size;
    uint32_t read_only, pad; /* the caller cannot write them; bind them with MALI_BIND_READONLY */
};

enum {
    MALI_BIND_READONLY = 1,
    MALI_BIND_NOEXEC = 2,
    MALI_BIND_UNCACHED = 4
}; /* as DRM_PANTHOR_VM_BIND_OP_MAP_* */
struct mali_vm_bind {
    uint32_t vm, bo; /* bo 0: unmap */
    uint32_t flags, pad;
    uint64_t bo_offset, va, size;
};

struct mali_group_create {
    uint32_t vm, queue_count;
    uint32_t ring_size[MALI_MAX_QUEUES];
    uint8_t queue_priority[MALI_MAX_QUEUES];
    uint8_t max_compute_cores, max_fragment_cores, max_tiler_cores, group_priority;
    uint64_t compute_core_mask, fragment_core_mask, tiler_core_mask;
};

struct mali_group_submit {
    uint32_t group, queue;
    uint64_t cs_va;
    uint32_t cs_size, latest_flush;
};
struct mali_group_job {
    uint64_t seqno; /* counted from 1 for each queue */
};
struct mali_group_state {
    uint32_t fatal_queues, pad;
};

struct mali_heap_create {
    uint32_t vm, initial_chunk_count, chunk_size;
    uint32_t max_chunk_count; /* it grows up to this while a job runs; 0: not at all */
};
struct mali_heap {
    uint32_t handle, pad;
    uint64_t ctx_va, first_chunk_va;
};

#define MALI_MAX_SURFACES 32
enum mali_writing_step {
    MALI_WRITING_ENDS,
    MALI_WRITING_BEGINS,
    MALI_WRITING_BEGINS_DISPLAYED, /* for root: if the display has shown it lately, as it is the one that waits */
};
struct mali_surface_writing {
    uint32_t surface; /* its number */
    uint32_t
        step; /* mali_writing_step. Each beginning has one end; those of a program that is gone end by themselves. */
};
struct mali_surface_wait {
    uint32_t count, timeout_us; /* 100 ms at most */
    uint32_t surface[MALI_MAX_SURFACES];
};

#endif
