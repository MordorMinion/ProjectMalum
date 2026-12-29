/* MPP's system layer on the kernel's driver (../malum-kext/vdec_uapi.h), in place of its files for Linux: buffers, the
 * device, the platform. A buffer's "file descriptor" is its handle in the service.
 *
 * The program has one connection, so all its decoders share an address space in the decoder's IOMMU.
 *
 * SPDX-License-Identifier: MIT */
#include "mpp_malum.h"

#include <IOKit/IOKitLib.h>
#include <pthread.h>
#include <string.h>

#include "allocator_dma_heap.h"
#include "allocator_drm.h"
#include "allocator_ext_dma.h"
#include "allocator_ion.h"
#include "mpp_device.h"
#include "mpp_dmabuf.h"
#include "mpp_eventfd.h"
#include "mpp_log.h"
#include "mpp_mem.h"
#include "mpp_platform.h"
#include "mpp_runtime.h"
#include "mpp_service.h"
#include "mpp_service_api.h"
#include "mpp_soc.h"
#include "vcodec_service_api.h"
#include "vdec_uapi.h"

/* ---- the connection and the buffers ---- */

enum { HANDLES = 2049 }; /* vdec_rk3588.cpp has 2048 */
static struct {
    uint32_t address;
    size_t size;
    void *memory;         /* 0: imported */
    void (*free)(void *); /* of an imported one: MPP has no reference to it any more */
    void *arg;
    bool cached;
} g_buffer[HANDLES];

static io_connect_t connection(void) {
    static io_connect_t connection;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    if (!connection) {
        io_service_t service =
            IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(VDEC_ACCELERATOR));
        if (service) {
            if (IOServiceOpen(service, mach_task_self(), VDEC_CLIENT_TYPE, &connection)) connection = 0;
            IOObjectRelease(service);
        }
    }
    pthread_mutex_unlock(&lock);
    return connection;
}

static kern_return_t call(uint32_t selector, const void *in, size_t in_size, void *out, size_t out_size) {
    const io_connect_t to = connection();
    return to ? IOConnectCallStructMethod(to, selector, in, in_size, out, out ? &out_size : NULL)
              : kIOReturnNoDevice;
}

static bool there(void) {
    struct vdec_info info;
    return call(VDEC_INFO, NULL, 0, &info, sizeof info) == KERN_SUCCESS;
}

void mpp_singleton_init(void);
static void start(void) {
    mpp_singleton_init();
}
bool malum_video_start(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (!there()) return false;
    pthread_once(&once, start);
    return true;
}

static int keep(const struct vdec_buffer *buffer, void *memory) {
    if (buffer->handle == 0 || buffer->handle >= HANDLES) return -1;
    g_buffer[buffer->handle].address = buffer->address;
    g_buffer[buffer->handle].size = (size_t)buffer->size;
    g_buffer[buffer->handle].memory = memory;
    return (int)buffer->handle;
}

int malum_video_import(uint32_t surface, uint32_t offset, size_t size, void (*free)(void *), void *arg) {
    const struct vdec_import import = {.surface = surface};
    struct vdec_buffer buffer;
    if (call(VDEC_BUFFER_IMPORT, &import, sizeof import, &buffer, sizeof buffer)) return -1;
    const int handle = keep(&buffer, NULL);
    if (offset > buffer.size || size > buffer.size - offset) {
        malum_video_release(handle);
        return -1;
    }
    if (handle > 0) {
        g_buffer[handle].address += offset;
        g_buffer[handle].free = free;
        g_buffer[handle].arg = arg;
    }
    return handle;
}

void malum_video_release(int handle) {
    if (handle <= 0 || handle >= HANDLES) return;
    const struct vdec_buffer buffer = {.handle = (uint32_t)handle};
    if (g_buffer[handle].memory)
        IOConnectUnmapMemory64(connection(), (uint32_t)handle, mach_task_self(),
                               (mach_vm_address_t)g_buffer[handle].memory);
    memset(&g_buffer[handle], 0, sizeof g_buffer[handle]);
    (void)call(VDEC_BUFFER_DESTROY, &buffer, sizeof buffer, NULL, 0);
}

static bool within(const struct malum_picture *p, size_t height) {
    const size_t size = p->handle > 0 && p->handle < HANDLES ? g_buffer[p->handle].size : 0;
    return p->stride && height <= size / p->stride && p->luma <= size - p->stride * height &&
           p->chroma <= size && p->stride * (height / 2) <= size - p->chroma;
}
bool malum_video_unpack(const struct malum_picture *from, const struct malum_picture *to, size_t width,
                        size_t height) {
    if (!within(from, height) || !within(to, height)) return false;
    const uint32_t in = g_buffer[from->handle].address, out = g_buffer[to->handle].address;
    const struct vdec_unpack job = {.from_luma = in + (uint32_t)from->luma,
                                    .from_chroma = in + (uint32_t)from->chroma,
                                    .from_stride = (uint32_t)from->stride,
                                    .to_luma = out + (uint32_t)to->luma,
                                    .to_chroma = out + (uint32_t)to->chroma,
                                    .to_stride = (uint32_t)to->stride,
                                    .width = (uint32_t)width,
                                    .height = (uint32_t)height};
    return call(VDEC_UNPACK, &job, sizeof job, NULL, 0) == KERN_SUCCESS;
}

/* Write-combined unless the group was made with MPP_BUFFER_FLAGS_CACHABLE: MPP writes what the decoder reads, and reads back next to
 * nothing. */
static MPP_RET memory_alloc(void *ctx, MppBufferInfo *info) {
    const bool cached = ((MppAllocFlagType)(uintptr_t)ctx & MPP_ALLOC_FLAG_CACHABLE) != 0;
    struct vdec_buffer buffer = {.size = info->size, .flags = cached ? VDEC_CACHED : 0};
    mach_vm_address_t at = 0;
    mach_vm_size_t size = 0;
    if (call(VDEC_BUFFER_CREATE, &buffer, sizeof buffer, &buffer, sizeof buffer)) return MPP_ERR_MALLOC;
    if (IOConnectMapMemory64(connection(), buffer.handle, mach_task_self(), &at, &size,
                             kIOMapAnywhere | (cached ? kIOMapCopybackCache : kIOMapWriteCombineCache))) {
        (void)keep(&buffer, NULL);
        malum_video_release((int)buffer.handle);
        return MPP_ERR_MALLOC;
    }
    info->fd = keep(&buffer, (void *)at);
    g_buffer[buffer.handle].cached = cached;
    info->ptr = (void *)at;
    info->hnd = NULL;
    return MPP_OK;
}
static MPP_RET memory_free(void *ctx, MppBufferInfo *info) {
    (void)ctx;
    malum_video_release(info->fd);
    return MPP_OK;
}
/* Surfaces stay their owner's (malum_video_import()). */
static MPP_RET memory_import(void *ctx, MppBufferInfo *info) {
    (void)ctx;
    return info->fd > 0 && info->fd < HANDLES && g_buffer[info->fd].size ? MPP_OK : MPP_ERR_VALUE;
}
static MPP_RET memory_release(void *ctx, MppBufferInfo *info) {
    (void)ctx;
    if (info->fd > 0 && info->fd < HANDLES && g_buffer[info->fd].free)
        g_buffer[info->fd].free(g_buffer[info->fd].arg);
    return MPP_OK;
}
static MPP_RET memory_nothing(void *ctx, MppBufferInfo *info) {
    (void)ctx, (void)info;
    return MPP_OK;
}
/* The "context" is the flags. MPP takes 0 for none, so there is one bit more. */
static MPP_RET memory_open(void **ctx, size_t alignment, MppAllocFlagType flags) {
    (void)alignment;
    *ctx = (void *)(uintptr_t)(flags | 1u << 30);
    return MPP_OK;
}
static MppAllocFlagType memory_flags(void *ctx) {
    return (MppAllocFlagType)(uintptr_t)ctx & MPP_ALLOC_FLAG_TYPE_MASK;
}
static MPP_RET memory_close(void *ctx) {
    (void)ctx;
    return MPP_OK;
}
#define MEMORY(kind, title)                                                                                  \
    {.type = kind,                                                                                           \
     .name = title,                                                                                          \
     .open = memory_open,                                                                                    \
     .close = memory_close,                                                                                  \
     .alloc = memory_alloc,                                                                                  \
     .free = memory_free,                                                                                    \
     .import = memory_import,                                                                                \
     .release = memory_release,                                                                              \
     .mmap = memory_nothing,                                                                                 \
     .flags = memory_flags}
os_allocator allocator_dma_heap = MEMORY(MPP_BUFFER_TYPE_DMA_HEAP, "malum");
os_allocator allocator_ext_dma = MEMORY(MPP_BUFFER_TYPE_EXT_DMA, "malum surface");
os_allocator allocator_drm = MEMORY(MPP_BUFFER_TYPE_DRM, "malum");
os_allocator allocator_ion = MEMORY(MPP_BUFFER_TYPE_ION, "malum");

/* ---- the device ---- */

struct device {
    bool av1;
    union {
        struct vdec_job job;
        struct vdec_av1_job av1_job;
    };
    uint32_t offset[VDEC_AV1_REGISTERS];
    MppDevRegRdCfg read[8];
    unsigned reads;
};

/* Which registers hold buffers, by the format in register 9. All of them have the buffers for rows (128 to 142) and those of the
 * reference pictures. */
static bool holds_buffer(uint32_t format, unsigned at) {
    if (at < 128 || at > 199) return false;
    if (at <= 142) return true;
    if (format == 2) return at == 160 || at == 162 || (at >= 164 && at <= 172) || at >= 180; /* VP9 */
    return at == 161 || at >= 163; /* 0 HEVC, 1 H.264 */
}

/* The AV1 decoder's registers for the lower half of an address: Rockchip's kernel, mpp_av1dec.c (GPL-2.0+ or MIT, used under MIT). The
 * upper halves are 0, as all addresses have 32 bits. */
static const uint16_t kAv1Buffers[] = {65,  67,  69,  71,  73,  75,  77,  79,  81,  83,  85,  87,  89,  91,
                                       93,  95,  97,  99,  101, 103, 105, 107, 109, 111, 113, 115, 117, 133,
                                       135, 137, 139, 141, 143, 145, 147, 167, 169, 171, 173, 175, 177, 179,
                                       183, 190, 192, 194, 196, 198, 200, 202, 204, 224, 226, 228, 230, 232,
                                       234, 236, 238, 326, 328, 339, 341, 348, 350, 505, 507};

static bool av1_open(struct vdec_info *info) {
    return call(VDEC_AV1_OPEN, NULL, 0, info, sizeof *info) == KERN_SUCCESS;
}

static MPP_RET device_open(void *ctx, MppClientType type) {
    struct device *d = ctx;
    struct vdec_info info;
    memset(d, 0, sizeof *d);
    d->av1 = type == VPU_CLIENT_AV1DEC;
    return d->av1 ? (av1_open(&info) ? MPP_OK : MPP_NOK)
                  : (type == VPU_CLIENT_RKVDEC && connection() ? MPP_OK : MPP_NOK);
}
static MPP_RET device_close(void *ctx) {
    (void)ctx;
    return MPP_OK;
}
static MPP_RET device_write(void *ctx, MppDevRegWrCfg *cfg) {
    struct device *d = ctx;
    const size_t size = d->av1 ? sizeof d->av1_job : sizeof d->job;
    if (cfg->offset % 4 || cfg->size % 4 || cfg->offset > size || cfg->size > size - cfg->offset)
        return MPP_ERR_VALUE;
    memcpy((char *)(d->av1 ? d->av1_job.reg : d->job.reg) + cfg->offset, cfg->reg, cfg->size);
    return MPP_OK;
}
static MPP_RET device_read(void *ctx, MppDevRegRdCfg *cfg) {
    struct device *d = ctx;
    if (d->reads == sizeof d->read / sizeof *d->read) return MPP_ERR_VALUE;
    d->read[d->reads++] = *cfg;
    return MPP_OK;
}
static MPP_RET device_offset(void *ctx, MppDevRegOffsetCfg *cfg) {
    struct device *d = ctx;
    if (cfg->reg_idx >= (d->av1 ? VDEC_AV1_REGISTERS : VDEC_REGISTERS)) return MPP_ERR_VALUE;
    d->offset[cfg->reg_idx] += cfg->offset;
    return MPP_OK;
}
static MPP_RET device_offsets(void *ctx, MppDevRegOffCfgs *cfgs) {
    MPP_RET ret = MPP_OK;
    for (int i = 0; ret == MPP_OK && i < cfgs->count; i++)
        ret = device_offset(ctx, &cfgs->cfgs[i]);
    return ret;
}
static MPP_RET device_rows(void *ctx,
                           MppDevRcbInfoCfg *cfg) { /* for the chip's own SRAM, which is not used */
    (void)ctx, (void)cfg;
    return MPP_OK;
}
static uint32_t address_of(const struct device *d, uint32_t handle, unsigned at) {
    return handle < HANDLES && g_buffer[handle].size ? g_buffer[handle].address + d->offset[at] : 0;
}

/* All that MPP wants to know of the registers afterwards is in the first of them, and in no other. */
static MPP_RET av1_send(struct device *d) {
    struct vdec_av1_result result = {0};
    for (size_t i = 0; i < sizeof kAv1Buffers / sizeof *kAv1Buffers; i++) {
        uint32_t *const reg = &d->av1_job.reg[kAv1Buffers[i]];
        if (*reg) *reg = address_of(d, *reg, kAv1Buffers[i]);
    }
    const kern_return_t ran = call(VDEC_AV1_RUN, &d->av1_job, sizeof d->av1_job, &result, sizeof result);
    for (unsigned i = 0; i < d->reads; i++)
        if (d->read[i].offset == 0 && d->read[i].size >= 8) ((uint32_t *)d->read[i].reg)[1] = result.status;
    memset(d, 0, sizeof *d);
    d->av1 = true;
    if (ran) mpp_err_f("a picture was not decoded: 0x%x\n", ran);
    return MPP_OK; /* a status of 0 is an error to the caller */
}

/* The service returns when the picture is done. Its answer goes where this job wants it, as MPP may send the next before it asks. */
static MPP_RET device_send(void *ctx) {
    struct device *d = ctx;
    if (d->av1) return av1_send(d);
    struct vdec_result result;
    memset(&result, 0, sizeof result);
    const uint32_t format = d->job.reg[9] & 0x3ff;
    for (unsigned i = 128; i < 200; i++) {
        const uint32_t handle = d->job.reg[i];
        if (!holds_buffer(format, i) || !handle) continue;
        d->job.reg[i] = address_of(d, handle, i);
    }
    const kern_return_t ran = call(VDEC_RUN, &d->job, sizeof d->job, &result, sizeof result);
    for (unsigned i = 0; i < d->reads; i++) {
        const MppDevRegRdCfg *r = &d->read[i];
        const size_t from = r->offset - VDEC_STATUS * 4;
        if (r->offset >= VDEC_STATUS * 4 && from < sizeof result.status &&
            r->size <= sizeof result.status - from)
            memcpy(r->reg, (char *)result.status + from, r->size);
    }
    memset(d, 0, sizeof *d);
    if (ran) mpp_err_f("a picture was not decoded: 0x%x\n", ran);
    return MPP_OK; /* a status of 0 is an error to the caller */
}
static MPP_RET device_poll(void *ctx, MppDevPollCfg *cfg) {
    (void)ctx, (void)cfg;
    return MPP_OK;
}
static MPP_RET device_info(void *ctx, MppDevInfoCfg *cfg) {
    (void)ctx, (void)cfg;
    return MPP_OK;
}
#define DEVICE                                                                                               \
    {.name = "malum",                                                                                        \
     .ctx_size = sizeof(struct device),                                                                      \
     .init = device_open,                                                                                    \
     .deinit = device_close,                                                                                 \
     .reg_wr = device_write,                                                                                 \
     .reg_rd = device_read,                                                                                  \
     .reg_offset = device_offset,                                                                            \
     .reg_offs = device_offsets,                                                                             \
     .rcb_info = device_rows,                                                                                \
     .set_info = device_info,                                                                                \
     .cmd_send = device_send,                                                                                \
     .cmd_poll = device_poll}
const MppDevApi mpp_service_api = DEVICE;
const MppDevApi vcodec_service_api = DEVICE;

/* ---- the platform ---- */

MppIoctlVersion mpp_get_ioctl_version(void) {
    return IOCTL_MPP_SERVICE_V1;
}
MppKernelVersion mpp_get_kernel_version(void) {
    return KERNEL_5_10;
}
rk_u32 mpp_get_2d_hw_flag(void) {
    return 0;
}
rk_u32 mpp_get_vcodec_type(void) {
    return 1u << VPU_CLIENT_RKVDEC | 1u << VPU_CLIENT_AV1DEC;
}
rk_u32 mpp_get_client_hw_id(RK_S32 client_type) {
    struct vdec_info info = {0};
    if (client_type == VPU_CLIENT_RKVDEC) (void)call(VDEC_INFO, NULL, 0, &info, sizeof info);
    if (client_type == VPU_CLIENT_AV1DEC) (void)av1_open(&info);
    return info.hardware;
}
const MppServiceCmdCap *mpp_get_mpp_service_cmd_cap(void) {
    static const MppServiceCmdCap cap;
    return &cap;
}
rk_u32 mpp_rt_allcator_is_valid(MppBufferType type) {
    return type == MPP_BUFFER_TYPE_DMA_HEAP;
}
const char *mpp_rt_get_rw_path(void) {
    return "/tmp/";
}
rk_u32 mpp_rt_get_kmpp_cap(const char *module, const char *group, const char *name) {
    (void)module, (void)group, (void)name;
    return 0;
}
RK_S32 mpp_eventfd_get(RK_U32 init) {
    (void)init;
    return -1;
}
RK_S32 mpp_eventfd_put(RK_S32 fd) {
    (void)fd;
    return 0;
}
RK_S32 mpp_eventfd_read(RK_S32 fd, RK_U64 *val, RK_S64 timeout) {
    (void)fd, (void)val, (void)timeout;
    return ENOSYS;
}
RK_S32 mpp_eventfd_write(RK_S32 fd, RK_U64 val) {
    (void)fd, (void)val;
    return ENOSYS;
}
/* What the caches have goes to memory, and they forget it. Surfaces are looked after by the program. */
static MPP_RET sync_part(RK_S32 fd, RK_U32 offset, size_t length) {
    if (fd > 0 && fd < HANDLES && g_buffer[fd].memory && g_buffer[fd].cached && offset < g_buffer[fd].size) {
        const uintptr_t from = (uintptr_t)g_buffer[fd].memory + offset;
        if (length > g_buffer[fd].size - offset) length = g_buffer[fd].size - offset;
        for (uintptr_t line = from & ~(uintptr_t)63; line < from + length; line += 64)
            __asm__ volatile("dc civac, %0" : : "r"(line) : "memory");
    }
    __asm__ volatile("dsb sy" : : : "memory");
    return MPP_OK;
}
MPP_RET mpp_dmabuf_sync_begin(RK_S32 fd, RK_S32 ro, const char *caller) {
    (void)ro, (void)caller;
    return sync_part(fd, 0, SIZE_MAX);
}
MPP_RET mpp_dmabuf_sync_end(RK_S32 fd, RK_S32 ro, const char *caller) {
    (void)ro, (void)caller;
    return sync_part(fd, 0, SIZE_MAX);
}
MPP_RET mpp_dmabuf_sync_partial_begin(RK_S32 fd, RK_S32 ro, RK_U32 offset, RK_U32 length,
                                      const char *caller) {
    (void)ro, (void)caller;
    return sync_part(fd, offset, length);
}
MPP_RET mpp_dmabuf_sync_partial_end(RK_S32 fd, RK_S32 ro, RK_U32 offset, RK_U32 length, const char *caller) {
    (void)ro, (void)caller;
    return sync_part(fd, offset, length);
}
MPP_RET mpp_dmabuf_set_name(RK_S32 fd, const char *name, const char *caller) {
    (void)fd, (void)name, (void)caller;
    return MPP_OK;
}
RK_U32 mpp_dmabuf_sync_partial_support(void) {
    return 1;
}

/* ---- parts of MPP that are left out: encoders, the video post-processor, MPP in the kernel, its command line ---- */

#define LEFT_OUT(name, result)                                                                               \
    __typeof__(result) name(void) {                                                                          \
        return result;                                                                                       \
    }
LEFT_OUT(mpp_enc_init_v2, MPP_NOK)
LEFT_OUT(mpp_enc_deinit_v2, MPP_NOK)
LEFT_OUT(mpp_enc_start_v2, MPP_NOK)
LEFT_OUT(mpp_enc_start_async, MPP_NOK)
LEFT_OUT(mpp_enc_stop_v2, MPP_NOK)
LEFT_OUT(mpp_enc_reset_v2, MPP_NOK)
LEFT_OUT(mpp_enc_notify_v2, MPP_NOK)
LEFT_OUT(mpp_enc_control_v2, MPP_NOK)
LEFT_OUT(mpp_sys_attach, MPP_OK)
LEFT_OUT(mpp_sys_detach, MPP_OK)
LEFT_OUT(mpp_get_api, (void *)NULL)
LEFT_OUT(get_iep_ctx, (void *)NULL)
void put_iep_ctx(void) {}
void show_mpp_version(void) {}
