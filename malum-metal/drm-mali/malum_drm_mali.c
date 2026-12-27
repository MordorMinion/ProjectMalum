/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The part of libdrm that Mesa's panfrost uses for a Mali with command streams, over the MalumMali service (mali_uapi.h)
 * instead of Linux' Panthor driver. Derived from darwin-drm/drm_darwin.c of https://github.com/Ken-u/MaliMetal at ed4d549 (see
 * THIRD_PARTY_NOTICES.md).
 *
 * A process has one connection to the service. The DRM descriptor is one of STAND_IN, which Mesa may duplicate and close.
 * Sync objects live here: a fence is "job n of queue q of group g", and is signaled when the job counter that the driver
 * maps into this process has reached n. The kernel driver does not queue anything, so a submission first waits here for
 * what it depends on, except for jobs of its own queue, which run in order anyway.
 *
 * Not there: buffers and sync objects shared with other processes. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "drm-uapi/panthor_drm.h"
#include "iokit_min.h"
#include "mali_uapi.h"
#include "xf86drm.h"

#define kIOReturnNotPermitted ((kern_return_t)0xe00002e2)
#define kIOReturnTimeout ((kern_return_t)0xe00002d6)

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER; /* all tables; not held during a call or a wait */
static io_connect_t g_conn;
static struct mali_dev_info g_info;
/* A file that every sandbox lets a program read: Safari's GPU process may not even open /dev/null. */
#define STAND_IN "/System/Library/CoreServices/SystemVersion.plist"
static struct stat g_stand_in;

static int to_errno(kern_return_t kr) {
    switch (kr) {
    case KERN_SUCCESS:
        return 0;
    case kIOReturnBadArgument:
        return EINVAL;
    case kIOReturnNoMemory:
        return ENOMEM;
    case kIOReturnBusy:
        return EBUSY;
    case kIOReturnNotFound:
        return ENOENT;
    case kIOReturnTimeout:
        return ETIMEDOUT;
    case kIOReturnNotPrivileged:
    case kIOReturnNotPermitted:
        return EPERM;
    default:
        return EIO;
    }
}

/* 0 or -errno */
static int call(unsigned selector, const void *in, size_t in_size, void *out, size_t out_size) {
    return -to_errno(IOConnectCallStructMethod(g_conn, selector, in, in_size, out, out ? &out_size : NULL));
}
static int call_handle(unsigned selector, uint32_t handle) {
    const struct mali_handle in = {handle, 0};
    return call(selector, &in, sizeof in, NULL, 0);
}

/* libdrm returns the negative error and leaves errno set. */
static int result(int ret) {
    if (ret < 0) errno = -ret;
    return ret;
}

int malum_drm_open(void) {
    int ret = 0;
    pthread_mutex_lock(&g_lock);
    if (!g_conn) {
        io_service_t service =
            IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching(MALI_ACCELERATOR));
        ret = service ? -to_errno(IOServiceOpen(service, mach_task_self(), MALI_CLIENT_TYPE, &g_conn))
                      : -ENODEV;
        if (service) IOObjectRelease(service);
        if (!ret) ret = call(MALI_DEV_QUERY, NULL, 0, &g_info, sizeof g_info);
        if (!ret && stat(STAND_IN, &g_stand_in)) ret = -errno;
        if (ret) {
            if (g_conn) IOServiceClose(g_conn);
            g_conn = 0;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return ret ? (errno = -ret, -1) : open(STAND_IN, O_RDONLY | O_CLOEXEC);
}

static int is_drm_fd(int fd) {
    struct stat st;
    return g_conn && fd >= 0 && fstat(fd, &st) == 0 && st.st_dev == g_stand_in.st_dev &&
           st.st_ino == g_stand_in.st_ino;
}

static int64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts); /* what Mesa's os_time_get_nano() uses for absolute timeouts */
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/* ---- groups and fences ---- */

#define MAX_GROUPS 8
#define JOB_TIMEOUT_NS 5000000000ll /* as Panthor's */

struct group {
    uint32_t id; /* 0: free entry */
    uint32_t generation, queues;
    volatile _Atomic uint64_t *done; /* queue q's counter is done[2 * q] */
    uint64_t last[MALI_MAX_QUEUES];
    uint32_t fatal; /* these queues do not run any more */
    /* for the timeout */
    uint64_t seen[MALI_MAX_QUEUES];
    int64_t progress[MALI_MAX_QUEUES];
};
static struct group g_groups[MAX_GROUPS];

struct job {
    uint32_t group, generation, queue;
    uint64_t number;
};
/* Signaled when all jobs are. A process has few queues, so 16 is more than there are. */
struct fence {
    unsigned count;
    int lost; /* one of its jobs did not finish: its group was lost before */
    struct job job[16];
};

static struct group *group_find(uint32_t id) {
    for (int i = 0; id && i < MAX_GROUPS; ++i)
        if (g_groups[i].id == id) return &g_groups[i];
    return NULL;
}

static int job_done(const struct job *job) {
    const struct group *g = group_find(job->group);
    return !g || g->generation != job->generation || (g->fatal >> job->queue & 1) ||
           atomic_load_explicit(&g->done[2 * job->queue], memory_order_acquire) >= job->number;
}

static int job_lost(const struct job *job) {
    const struct group *g = group_find(job->group);
    return g && g->generation == job->generation && (g->fatal >> job->queue & 1) &&
           atomic_load_explicit(&g->done[2 * job->queue], memory_order_acquire) < job->number;
}

static int fence_done(struct fence *fence) {
    unsigned left = 0;
    for (unsigned i = 0; i < fence->count; ++i) {
        fence->lost |= job_lost(&fence->job[i]);
        if (!job_done(&fence->job[i])) fence->job[left++] = fence->job[i];
    }
    fence->count = left;
    return left == 0;
}

static int fence_add(struct fence *to, const struct fence *from) {
    to->lost |= from->lost;
    for (unsigned i = 0; i < from->count; ++i) {
        const struct job *job = &from->job[i];
        unsigned k = 0;
        while (k < to->count && (to->job[k].group != job->group || to->job[k].generation != job->generation ||
                                 to->job[k].queue != job->queue))
            ++k;
        if (k == to->count) {
            if (k == 16) {
                (void)fence_done(to);
                if (to->count == 16) return -ENOMEM;
                k = to->count;
            }
            to->job[to->count++] = *job;
        } else if (to->job[k].number < job->number) {
            to->job[k].number = job->number;
        }
    }
    return 0;
}

/* The driver has no interrupts: whoever waits asks it to look after the groups with work, about every millisecond. */
static void look_after_groups(void) {
    static _Atomic int64_t last;
    const int64_t now = now_ns();
    int64_t before = atomic_load(&last);
    if (now - before < 1000000 || !atomic_compare_exchange_strong(&last, &before, now)) return;
    for (int i = 0; i < MAX_GROUPS; ++i) {
        pthread_mutex_lock(&g_lock);
        struct group *g = &g_groups[i];
        const uint32_t id = g->id, generation = g->generation;
        uint32_t stuck = 0;
        int busy = 0;
        for (uint32_t q = 0; id && q < g->queues; ++q) {
            const uint64_t done = atomic_load(&g->done[2 * q]);
            if (done >= g->last[q] || done != g->seen[q] || !g->progress[q]) g->progress[q] = now;
            g->seen[q] = done;
            busy |= done < g->last[q];
            if (now - g->progress[q] > JOB_TIMEOUT_NS) stuck |= 1u << q;
        }
        pthread_mutex_unlock(&g_lock);
        if (!busy) continue;
        const struct mali_handle in = {id, 0};
        struct mali_group_state state = {0};
        if (call(MALI_GROUP_STATE, &in, sizeof in, &state, sizeof state)) continue;
        pthread_mutex_lock(&g_lock);
        if (g->id == id && g->generation == generation && ((state.fatal_queues | stuck) & ~g->fatal)) {
            fprintf(stderr, "malum_drm_mali: group %u: queues 0x%x failed, 0x%x timed out\n", id,
                    state.fatal_queues, stuck);
            g->fatal |= state.fatal_queues | stuck;
        }
        pthread_mutex_unlock(&g_lock);
    }
}

static void nap(unsigned *spins) {
    look_after_groups();
    if (++*spins > 200) usleep(100);
}

/* ---- sync objects ---- */

struct point {
    uint64_t value;
    struct fence fence;
};
struct syncobj {
    int used, has_binary;
    struct fence binary;
    uint64_t completed;   /* the timeline up to here is done */
    uint64_t lost;        /* the last point of it whose work was lost */
    struct point *points; /* pending ones, ascending */
    unsigned count, capacity;
};
static struct syncobj *g_syncobjs; /* handle - 1 */
static unsigned g_syncobj_count;
static unsigned g_syncobj_free; /* all before this one are used */

static struct syncobj *syncobj_get(uint32_t handle) {
    return handle && handle <= g_syncobj_count && g_syncobjs[handle - 1].used ? &g_syncobjs[handle - 1]
                                                                              : NULL;
}

/* A point is done only when all earlier ones are. */
static void syncobj_advance(struct syncobj *so) {
    unsigned done = 0;
    while (done < so->count && fence_done(&so->points[done].fence)) {
        if (so->points[done].fence.lost) so->lost = so->points[done].value;
        so->completed = so->points[done++].value;
    }
    if (!done) return;
    so->count -= done;
    memmove(so->points, so->points + done, so->count * sizeof *so->points);
}

/* What to wait for to reach `point` (0: the binary fence, or all of the timeline). -ENOENT: nothing was attached yet. */
static int syncobj_find(struct syncobj *so, uint64_t point, struct fence *out) {
    out->count = 0;
    syncobj_advance(so);
    out->lost = so->lost && so->lost == (point ? point : so->completed);
    if (!point && so->has_binary) {
        *out = so->binary;
        return 0;
    }
    if (point ? so->completed >= point : so->completed && !so->count) return 0;
    if (!so->count || so->points[so->count - 1].value < point) return -ENOENT;
    for (unsigned i = 0; i < so->count; ++i) {
        const int ret = fence_add(out, &so->points[i].fence);
        if (ret) return ret;
        if (point && so->points[i].value >= point) break;
    }
    return 0;
}

static int syncobj_attach(struct syncobj *so, uint64_t point, const struct fence *fence) {
    if (!point) {
        so->binary = *fence;
        so->has_binary = 1;
        return 0;
    }
    if (so->count == so->capacity) {
        const unsigned capacity = so->capacity ? so->capacity * 2 : 8;
        struct point *points = realloc(so->points, capacity * sizeof *points);
        if (!points) return -ENOMEM;
        so->points = points;
        so->capacity = capacity;
    }
    unsigned at = so->count++;
    for (; at > 0 && so->points[at - 1].value > point; --at)
        so->points[at] = so->points[at - 1];
    so->points[at].value = point;
    so->points[at].fence = *fence;
    syncobj_advance(so);
    return 0;
}

int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle) {
    (void)fd;
    int ret = 0;
    pthread_mutex_lock(&g_lock);
    unsigned i = g_syncobj_free;
    while (i < g_syncobj_count && g_syncobjs[i].used)
        ++i;
    if (i == g_syncobj_count) {
        const unsigned count = i ? i * 2 : 64;
        struct syncobj *table = realloc(g_syncobjs, count * sizeof *table);
        if (table) {
            memset(table + i, 0, (count - i) * sizeof *table);
            g_syncobjs = table;
            g_syncobj_count = count;
        } else {
            ret = -ENOMEM;
        }
    }
    if (!ret) {
        g_syncobjs[i].used = 1;
        g_syncobj_free = i + 1;
        g_syncobjs[i].has_binary = (flags & DRM_SYNCOBJ_CREATE_SIGNALED) != 0;
        *handle = i + 1;
    }
    pthread_mutex_unlock(&g_lock);
    return result(ret);
}

int drmSyncobjDestroy(int fd, uint32_t handle) {
    (void)fd;
    pthread_mutex_lock(&g_lock);
    struct syncobj *so = syncobj_get(handle);
    if (so) {
        free(so->points);
        memset(so, 0, sizeof *so);
        if (handle - 1 < g_syncobj_free) g_syncobj_free = handle - 1;
    }
    pthread_mutex_unlock(&g_lock);
    return result(so ? 0 : -EINVAL);
}

int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t count) {
    (void)fd;
    int ret = 0;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < count && !ret; ++i) {
        struct syncobj *so = syncobj_get(handles[i]);
        if (so)
            so->has_binary = 0, so->count = 0, so->completed = 0, so->lost = 0, so->binary.count = 0;
        else
            ret = -EINVAL;
    }
    pthread_mutex_unlock(&g_lock);
    return result(ret);
}

int drmSyncobjTimelineSignal(int fd, const uint32_t *handles, uint64_t *points, uint32_t count) {
    (void)fd;
    const struct fence done = {0};
    int ret = 0;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < count && !ret; ++i) {
        struct syncobj *so = syncobj_get(handles[i]);
        ret = so ? syncobj_attach(so, points ? points[i] : 0, &done) : -EINVAL;
    }
    pthread_mutex_unlock(&g_lock);
    return result(ret);
}
int malum_drm_syncobj_copy(int fd, uint32_t from, uint32_t *copy) {
    const int ret = drmSyncobjCreate(fd, 0, copy);
    if (ret) return ret;
    if (!drmSyncobjTransfer(fd, *copy, 0, from, 0, 0)) return 0;
    (void)drmSyncobjDestroy(fd, *copy);
    return -1;
}

int malum_drm_syncobj_lost(uint32_t handle) {
    pthread_mutex_lock(&g_lock);
    struct syncobj *so = syncobj_get(handle);
    const int lost = so && so->has_binary && fence_done(&so->binary) && so->binary.lost;
    pthread_mutex_unlock(&g_lock);
    return lost;
}

int drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t count) {
    return drmSyncobjTimelineSignal(fd, handles, NULL, count);
}

int drmSyncobjQuery2(int fd, uint32_t *handles, uint64_t *points, uint32_t count, uint32_t flags) {
    (void)fd;
    int ret = 0;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < count && !ret; ++i) {
        struct syncobj *so = syncobj_get(handles[i]);
        if (!so) {
            ret = -EINVAL;
            break;
        }
        syncobj_advance(so);
        points[i] = (flags & DRM_SYNCOBJ_QUERY_FLAGS_LAST_SUBMITTED) && so->count
                        ? so->points[so->count - 1].value
                        : so->completed;
    }
    pthread_mutex_unlock(&g_lock);
    return result(ret);
}
int drmSyncobjQuery(int fd, uint32_t *handles, uint64_t *points, uint32_t count) {
    return drmSyncobjQuery2(fd, handles, points, count, 0);
}

int drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point, uint32_t src_handle,
                       uint64_t src_point, uint32_t flags) {
    (void)fd;
    (void)flags;
    pthread_mutex_lock(&g_lock);
    struct syncobj *src = syncobj_get(src_handle), *dst = syncobj_get(dst_handle);
    struct fence fence;
    int ret = src && dst ? syncobj_find(src, src_point, &fence) : -EINVAL;
    if (!ret) ret = syncobj_attach(dst, dst_point, &fence);
    pthread_mutex_unlock(&g_lock);
    return result(ret);
}

/* `deadline`: absolute time, INT64_MAX: none. `queue`: jobs of this queue need not be waited for. */
static int wait_for(const uint32_t *handles, const uint64_t *points, unsigned count, int64_t deadline,
                    unsigned flags, uint32_t *first, const struct job *queue) {
    unsigned spins = 0;
    const int all = (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) != 0;
    const int available = (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE) != 0;
    if (!count) return -EINVAL;
    for (;;) {
        unsigned ready = 0, first_ready = 0;
        int ret = 0;
        pthread_mutex_lock(&g_lock);
        for (unsigned i = 0; i < count && !ret; ++i) {
            struct syncobj *so = syncobj_get(handles[i]);
            struct fence fence;
            ret = so ? syncobj_find(so, points ? points[i] : 0, &fence) : -EINVAL;
            if (ret == -ENOENT) {
                ret = available || (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT) ? 0 : -EINVAL;
                continue;
            }
            if (ret) break;
            for (unsigned k = 0; queue && k < fence.count; ++k)
                if (fence.job[k].group == queue->group && fence.job[k].generation == queue->generation &&
                    fence.job[k].queue == queue->queue)
                    fence.job[k].number = 0;
            if (available || fence_done(&fence))
                if (!ready++) first_ready = i;
        }
        pthread_mutex_unlock(&g_lock);
        if (ret) return ret;
        if (all ? ready == count : ready > 0) {
            if (first) *first = first_ready;
            return 0;
        }
        if (deadline != INT64_MAX && now_ns() >= deadline) return -ETIME;
        nap(&spins);
    }
}

int drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned count, int64_t deadline,
                           unsigned flags, uint32_t *first) {
    (void)fd;
    return result(wait_for(handles, points, count, deadline, flags, first, NULL));
}
int drmSyncobjWait(int fd, uint32_t *handles, unsigned count, int64_t deadline, unsigned flags,
                   uint32_t *first) {
    return drmSyncobjTimelineWait(fd, handles, NULL, count, deadline, flags, first);
}

/* A sync file is another descriptor of STAND_IN; what it stands for is remembered by its number. */
static struct sync_file {
    int fd;
    struct fence fence;
} *g_sync_files;
static unsigned g_sync_file_count;

int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd) {
    const int file = dup(fd); /* and not F_DUPFD_CLOEXEC, for the same sandbox */
    if (file >= 0) (void)fcntl(file, F_SETFD, FD_CLOEXEC);
    if (file < 0) return -errno;
    pthread_mutex_lock(&g_lock);
    struct syncobj *so = syncobj_get(handle);
    struct fence fence;
    int ret = so ? syncobj_find(so, 0, &fence) : -EINVAL;
    if (!ret && (unsigned)file >= g_sync_file_count) {
        const unsigned count = (unsigned)file + 64;
        struct sync_file *files = realloc(g_sync_files, count * sizeof *files);
        if (files) {
            memset(files + g_sync_file_count, 0, (count - g_sync_file_count) * sizeof *files);
            g_sync_files = files;
            g_sync_file_count = count;
        } else {
            ret = -ENOMEM;
        }
    }
    if (!ret) {
        g_sync_files[file].fd = file + 1;
        g_sync_files[file].fence = fence;
        *sync_file_fd = file;
    }
    pthread_mutex_unlock(&g_lock);
    if (ret) close(file);
    return result(ret);
}

int drmSyncobjImportSyncFile(int fd, uint32_t handle, int file) {
    (void)fd;
    pthread_mutex_lock(&g_lock);
    struct syncobj *so = syncobj_get(handle);
    const int known = file >= 0 && (unsigned)file < g_sync_file_count && g_sync_files[file].fd == file + 1;
    const int ret = so && known ? syncobj_attach(so, 0, &g_sync_files[file].fence) : -EINVAL;
    pthread_mutex_unlock(&g_lock);
    return result(ret);
}

int drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd) {
    (void)fd, (void)handle, (void)obj_fd;
    return result(-ENOSYS);
}
int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle) {
    (void)fd, (void)obj_fd, (void)handle;
    return result(-ENOSYS);
}
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd) {
    (void)fd, (void)handle, (void)flags, (void)prime_fd;
    return result(-ENOSYS);
}

/* ---- memory mappings: Mesa's os_mmap and os_munmap (mesa-patches/0001) ---- */

static struct mapping {
    void *address;
    uint32_t handle;
} *g_mappings;
static unsigned g_mapping_count;

#define MAX_BUFFERS 32769         /* mali_state.hpp has 32768 */
#define CACHED_OFFSET 0x40000000u /* beside the handle in a buffer's mmap offset: map it cached */
static _Atomic uint8_t g_cached[MAX_BUFFERS];
static uint64_t g_bytes[MAX_BUFFERS]; /* of the buffers made here, by handle */
static _Atomic uint64_t g_allocated;  /* their sum */

/* Handles are this program's own, the smallest free one first, as on Linux: for every job Mesa goes through a table that has
 * a place for each handle up to the largest one in the job. The service numbers the buffers of all programs together. */
static _Atomic uint32_t g_service_handle[MAX_BUFFERS]; /* by handle; 0: free */
static uint32_t g_free_handle = 1;                     /* none below it is free */
static pthread_mutex_t g_handle_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t service_handle(uint32_t handle) {
    return handle < MAX_BUFFERS ? atomic_load(&g_service_handle[handle]) : 0;
}
/* The handle for a buffer the service has made. It has no more of them than there are handles here; 0 would be one that
 * did not come from it, and is given back. */
static uint32_t handle_new(uint32_t service) {
    if (!service) return 0;
    pthread_mutex_lock(&g_handle_lock);
    uint32_t handle = g_free_handle;
    while (handle < MAX_BUFFERS && atomic_load(&g_service_handle[handle]))
        ++handle;
    if (handle < MAX_BUFFERS) {
        atomic_store(&g_service_handle[handle], service);
        g_free_handle = handle + 1;
    }
    pthread_mutex_unlock(&g_handle_lock);
    if (handle < MAX_BUFFERS) return handle;
    (void)call_handle(MALI_BO_DESTROY, service);
    return 0;
}
static int handle_close(uint32_t handle) {
    const uint32_t service = service_handle(handle);
    const int ret = service ? call_handle(MALI_BO_DESTROY, service) : -EINVAL;
    if (ret) return ret;
    pthread_mutex_lock(&g_handle_lock);
    atomic_store(&g_service_handle[handle], 0);
    if (handle < g_free_handle) g_free_handle = handle;
    pthread_mutex_unlock(&g_handle_lock);
    return 0;
}

static int mapping_add(void *address, uint32_t handle) {
    unsigned i = 0;
    while (i < g_mapping_count && g_mappings[i].address)
        ++i;
    if (i == g_mapping_count) {
        const unsigned count = i ? i * 2 : 256;
        struct mapping *table = realloc(g_mappings, count * sizeof *table);
        if (!table) return 0;
        memset(table + i, 0, (count - i) * sizeof *table);
        g_mappings = table;
        g_mapping_count = count;
    }
    g_mappings[i] = (struct mapping){address, handle};
    return 1;
}

void *malum_drm_mmap(void *address, size_t length, int prot, int flags, int fd, off_t offset) {
    if (!is_drm_fd(fd)) return mmap(address, length, prot, flags, fd, offset);
    /* The flush counter: zero makes the GPU flush its caches before every job, which it has to without coherency. */
    if (offset >= (off_t)DRM_PANTHOR_USER_MMIO_OFFSET)
        return mmap(NULL, length, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
    mach_vm_address_t at = 0;
    mach_vm_size_t size = 0;
    const uint32_t handle = service_handle((uint32_t)(offset >> 12) & ~CACHED_OFFSET);
    const uint32_t mode = (offset >> 12) & CACHED_OFFSET ? kIOMapCopybackCache : kIOMapWriteCombineCache;
    kern_return_t kr = flags & MAP_FIXED || !handle ? kIOReturnBadArgument
                                                    : IOConnectMapMemory64(g_conn, handle, mach_task_self(),
                                                                           &at, &size, kIOMapAnywhere | mode);
    if (kr == KERN_SUCCESS) {
        pthread_mutex_lock(&g_lock);
        const int ok = size >= length && mapping_add((void *)(uintptr_t)at, handle);
        pthread_mutex_unlock(&g_lock);
        if (ok) return (void *)(uintptr_t)at;
        IOConnectUnmapMemory64(g_conn, handle, mach_task_self(), at);
        kr = kIOReturnNoMemory;
    }
    errno = to_errno(kr);
    return MAP_FAILED;
}

int malum_drm_munmap(void *address, size_t length) {
    uint32_t handle = 0;
    pthread_mutex_lock(&g_lock);
    for (unsigned i = 0; address && i < g_mapping_count && !handle; ++i)
        if (g_mappings[i].address == address) {
            handle = g_mappings[i].handle;
            g_mappings[i].address = NULL;
        }
    pthread_mutex_unlock(&g_lock);
    if (!handle) return munmap(address, length);
    const int ret = to_errno(IOConnectUnmapMemory64(g_conn, handle, mach_task_self(), (uintptr_t)address));
    return ret ? (errno = ret, -1) : 0;
}

/* ---- IOSurfaces ---- */

static _Atomic uint32_t g_surface_owner;
static _Atomic uint64_t g_surface_size[MAX_BUFFERS];
static uint64_t g_surface_of[MAX_BUFFERS]; /* owner and ID of an imported one */
static pthread_mutex_t g_surface_lock = PTHREAD_MUTEX_INITIALIZER;

void malum_drm_surface_owner(uint32_t pid) {
    atomic_store(&g_surface_owner, pid);
}
uint64_t malum_drm_surface_size(uint32_t handle) {
    return handle < MAX_BUFFERS ? atomic_load(&g_surface_size[handle]) : 0;
}
int malum_drm_surface_writing(uint32_t surface, int step) {
    const struct mali_surface_writing in = {surface, (uint32_t)step};
    return result(call(MALI_SURFACE_WRITING, &in, sizeof in, NULL, 0));
}
int malum_drm_surfaces_wait(const uint32_t *surfaces, unsigned count, unsigned timeout_us) {
    struct mali_surface_wait in = {count, timeout_us, {0}};
    if (count > MALI_MAX_SURFACES) return result(-EINVAL);
    memcpy(in.surface, surfaces, count * sizeof *surfaces);
    return result(call(MALI_SURFACE_WAIT, &in, sizeof in, NULL, 0));
}
/* Numbers that no IOSurface has */
#define MEMORY_NUMBER 0x40000000

int malum_drm_import_memory(void *memory, size_t size, int read_only) {
    const struct mali_bo_user in = {(uintptr_t)memory, size, (uint32_t)read_only, 0};
    struct mali_bo bo = {0};
    const int ret = call(MALI_BO_USER, &in, sizeof in, &bo, sizeof bo);
    const uint32_t handle = ret ? 0 : handle_new(bo.handle);
    if (!handle) return errno = ret ? -ret : ENOMEM, -1;
    atomic_store(&g_surface_size[handle], bo.size);
    atomic_store(&g_cached[handle], 0);
    return MEMORY_NUMBER | (int)handle;
}
uint32_t malum_drm_memory_handle(int number) {
    return (uint32_t)number & ~(uint32_t)MEMORY_NUMBER;
}

int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle) {
    (void)fd;
    if (prime_fd >= MEMORY_NUMBER) {
        *handle = malum_drm_memory_handle(prime_fd);
        return 0;
    }
    const uint32_t owner = atomic_load(&g_surface_owner); /* 0: nobody said, so this process */
    const struct mali_bo_import in = {(uint32_t)prime_fd, owner ? owner : (uint32_t)getpid()};
    const uint64_t of = (uint64_t)in.pid << 32 | in.surface;
    struct mali_bo bo = {0};
    uint32_t found = 0;
    int ret = 0;
    pthread_mutex_lock(&g_surface_lock);
    /* As on Linux, one buffer has one handle, however often it is imported. An open one keeps its surface's ID taken. */
    for (uint32_t i = 1; i < MAX_BUFFERS && !found; ++i)
        if (g_surface_of[i] == of) found = i;
    if (!found) {
        ret = call(MALI_BO_IMPORT, &in, sizeof in, &bo, sizeof bo);
        found = ret ? 0 : handle_new(bo.handle);
        if (found) {
            g_surface_of[found] = of;
            atomic_store(&g_surface_size[found], bo.size);
            atomic_store(&g_cached[found], 0);
        } else if (!ret)
            ret = -ENOMEM;
    }
    pthread_mutex_unlock(&g_surface_lock);
    *handle = found;
    return result(ret);
}

/* ---- ioctls ---- */

#define ELEMENT(dst, list, i)                                                                                \
    do {                                                                                                     \
        memset(&(dst), 0, sizeof(dst));                                                                      \
        memcpy(&(dst), (const char *)(uintptr_t)(list).array + (size_t)(i) * (list).stride,                  \
               (list).stride < sizeof(dst) ? (list).stride : sizeof(dst));                                   \
    } while (0)

static uint64_t point_of(const struct drm_panthor_sync_op *op) {
    const uint32_t type = op->flags & DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_MASK;
    return type == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ ? op->timeline_value : 0;
}

static int do_waits(const struct drm_panthor_obj_array *syncs, const struct job *queue) {
    int ret = 0;
    for (uint32_t i = 0; i < syncs->count && !ret; ++i) {
        struct drm_panthor_sync_op op;
        ELEMENT(op, *syncs, i);
        const uint64_t point = point_of(&op);
        if (!(op.flags & DRM_PANTHOR_SYNC_OP_SIGNAL))
            ret = wait_for(&op.handle, &point, 1, INT64_MAX, 0, NULL, queue);
    }
    return ret;
}

static int do_signals(const struct drm_panthor_obj_array *syncs, const struct fence *fence) {
    int ret = 0;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < syncs->count && !ret; ++i) {
        struct drm_panthor_sync_op op;
        ELEMENT(op, *syncs, i);
        if (!(op.flags & DRM_PANTHOR_SYNC_OP_SIGNAL)) continue;
        struct syncobj *so = syncobj_get(op.handle);
        ret = so ? syncobj_attach(so, point_of(&op), fence) : -EINVAL;
    }
    pthread_mutex_unlock(&g_lock);
    return ret;
}

static int dev_query(struct drm_panthor_dev_query *q) {
    union {
        struct drm_panthor_gpu_info gpu;
        struct drm_panthor_csif_info csif;
        struct drm_panthor_timestamp_info time;
        struct drm_panthor_group_priorities_info priorities;
    } u;
    uint32_t size;
    memset(&u, 0, sizeof u);
    switch (q->type) {
    case DRM_PANTHOR_DEV_QUERY_GPU_INFO:
        size = sizeof u.gpu;
        u.gpu.gpu_id = g_info.gpu_id;
        u.gpu.gpu_rev = g_info.gpu_rev;
        u.gpu.csf_id = g_info.csf_id;
        u.gpu.l2_features = g_info.l2_features;
        u.gpu.tiler_features = g_info.tiler_features;
        u.gpu.mem_features = g_info.mem_features;
        u.gpu.mmu_features = g_info.mmu_features;
        u.gpu.thread_features = g_info.thread_features;
        u.gpu.max_threads = g_info.max_threads;
        u.gpu.thread_max_workgroup_size = g_info.thread_max_workgroup_size;
        u.gpu.thread_max_barrier_size = g_info.thread_max_barrier_size;
        u.gpu.coherency_features = g_info.coherency_features;
        memcpy(u.gpu.texture_features, g_info.texture_features, sizeof u.gpu.texture_features);
        u.gpu.as_present = g_info.as_present;
        u.gpu.selected_coherency = DRM_PANTHOR_GPU_COHERENCY_NONE;
        u.gpu.shader_present = g_info.shader_present;
        u.gpu.l2_present = g_info.l2_present;
        u.gpu.tiler_present = g_info.tiler_present;
        u.gpu.core_features = g_info.core_features;
        break;
    case DRM_PANTHOR_DEV_QUERY_CSIF_INFO:
        size = sizeof u.csif;
        u.csif.csg_slot_count = g_info.csg_slot_count;
        u.csif.cs_slot_count = g_info.cs_slot_count;
        u.csif.cs_reg_count = g_info.cs_reg_count;
        u.csif.scoreboard_slot_count = g_info.scoreboard_slot_count;
        u.csif.unpreserved_cs_reg_count = g_info.unpreserved_cs_reg_count;
        break;
    case DRM_PANTHOR_DEV_QUERY_TIMESTAMP_INFO:
        size = sizeof u.time;
        __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(u.time.current_timestamp));
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(u.time.timestamp_frequency));
        break;
    case DRM_PANTHOR_DEV_QUERY_GROUP_PRIORITIES_INFO:
        size = sizeof u.priorities;
        u.priorities.allowed_mask = 1u << PANTHOR_GROUP_PRIORITY_LOW | 1u << PANTHOR_GROUP_PRIORITY_MEDIUM;
        break;
    default:
        return -EINVAL;
    }
    if (q->pointer) memcpy((void *)(uintptr_t)q->pointer, &u, q->size < size ? q->size : size);
    q->size = size;
    return 0;
}

static int vm_bind(struct drm_panthor_vm_bind *b) {
    for (uint32_t i = 0; i < b->ops.count; ++i) {
        struct drm_panthor_vm_bind_op op;
        ELEMENT(op, b->ops, i);
        int ret = do_waits(&op.syncs, NULL);
        const uint32_t type = op.flags & DRM_PANTHOR_VM_BIND_OP_TYPE_MASK;
        const int map = type == DRM_PANTHOR_VM_BIND_OP_TYPE_MAP;
        if (!ret && (map || type == DRM_PANTHOR_VM_BIND_OP_TYPE_UNMAP)) {
            const uint32_t service = map ? service_handle(op.bo_handle) : 0;
            const struct mali_vm_bind in = {b->vm_id, service, op.flags & 7u, 0, map ? op.bo_offset : 0,
                                            op.va,    op.size};
            ret = map && !service ? -EINVAL : call(MALI_VM_BIND, &in, sizeof in, NULL, 0);
        }
        const struct fence done = {0};
        if (!ret) ret = do_signals(&op.syncs, &done);
        if (ret) {
            b->ops.count = i; /* Panthor reports how far it came */
            return ret;
        }
    }
    return 0;
}

static int group_create(struct drm_panthor_group_create *gc) {
    struct mali_group_create in = {.vm = gc->vm_id, .queue_count = gc->queues.count};
    if (gc->queues.count == 0 || gc->queues.count > MALI_MAX_QUEUES) return -EINVAL;
    for (uint32_t q = 0; q < gc->queues.count; ++q) {
        struct drm_panthor_queue_create queue;
        ELEMENT(queue, gc->queues, q);
        in.ring_size[q] = queue.ringbuf_size;
        in.queue_priority[q] = queue.priority;
    }
    in.compute_core_mask = gc->compute_core_mask;
    in.fragment_core_mask = gc->fragment_core_mask;
    in.tiler_core_mask = gc->tiler_core_mask;
    in.max_compute_cores = gc->max_compute_cores;
    in.max_fragment_cores = gc->max_fragment_cores;
    in.max_tiler_cores = gc->max_tiler_cores;
    in.group_priority = (uint8_t)(3 + 4 * (gc->priority & 3)); /* the firmware has 0 to 15 */
    struct mali_handle out = {0};
    int ret = call(MALI_GROUP_CREATE, &in, sizeof in, &out, sizeof out);
    if (ret) return ret;
    mach_vm_address_t at = 0;
    mach_vm_size_t size = 0;
    ret = -to_errno(IOConnectMapMemory64(g_conn, MALI_MAP_SYNC | out.handle, mach_task_self(), &at, &size,
                                         kIOMapAnywhere | kIOMapWriteCombineCache));
    if (!ret) {
        static uint32_t generation;
        pthread_mutex_lock(&g_lock);
        struct group *g = NULL;
        for (int i = 0; i < MAX_GROUPS && !g; ++i)
            if (!g_groups[i].id) g = &g_groups[i];
        if (g)
            *g = (struct group){.id = out.handle,
                                .generation = ++generation,
                                .queues = gc->queues.count,
                                .done = (volatile _Atomic uint64_t *)(uintptr_t)at};
        else
            ret = -ENOMEM;
        pthread_mutex_unlock(&g_lock);
        if (ret) IOConnectUnmapMemory64(g_conn, MALI_MAP_SYNC | out.handle, mach_task_self(), at);
    }
    if (ret)
        (void)call_handle(MALI_GROUP_DESTROY, out.handle);
    else
        gc->group_handle = out.handle;
    return ret;
}

static int group_destroy(uint32_t id) {
    pthread_mutex_lock(&g_lock);
    struct group *g = group_find(id);
    const uintptr_t at = g ? (uintptr_t)g->done : 0;
    /* what waits for its jobs learns now which of them were lost */
    for (unsigned i = 0; g && g->fatal && i < g_syncobj_count; ++i) {
        (void)fence_done(&g_syncobjs[i].binary);
        syncobj_advance(&g_syncobjs[i]);
    }
    for (unsigned i = 0; g && g->fatal && i < g_sync_file_count; ++i)
        (void)fence_done(&g_sync_files[i].fence);
    if (g) *g = (struct group){0};
    pthread_mutex_unlock(&g_lock);
    if (!at) return -EINVAL;
    IOConnectUnmapMemory64(g_conn, MALI_MAP_SYNC | id, mach_task_self(), at);
    return call_handle(MALI_GROUP_DESTROY, id);
}

static _Atomic(void (*)(void)) before_submit;

void malum_drm_before_submit(void (*call)(void)) {
    atomic_store(&before_submit, call);
}

static int group_submit(struct drm_panthor_group_submit *gs) {
    for (uint32_t i = 0; i < gs->queue_submits.count; ++i) {
        struct drm_panthor_queue_submit qs;
        ELEMENT(qs, gs->queue_submits, i);
        pthread_mutex_lock(&g_lock);
        struct group *g = group_find(gs->group_handle);
        int ret = !g || qs.queue_index >= g->queues ? -EINVAL : g->fatal ? -ECANCELED : 0;
        struct job job = {gs->group_handle, g ? g->generation : 0, qs.queue_index,
                          ret ? 0 : g->last[qs.queue_index]};
        pthread_mutex_unlock(&g_lock);
        if (!ret) ret = do_waits(&qs.syncs, &job);
        if (!ret && qs.stream_size) {
            const struct mali_group_submit in = {gs->group_handle, qs.queue_index, qs.stream_addr,
                                                 qs.stream_size, qs.latest_flush};
            struct mali_group_job out = {0};
            unsigned spins = 0;
            void (*const before)(void) = atomic_load(&before_submit);
            if (before) before();
            __asm__ volatile("dsb sy" ::: "memory"); /* what the CPU wrote for this job */
            while ((ret = call(MALI_GROUP_SUBMIT, &in, sizeof in, &out, sizeof out)) == -EBUSY) {
                nap(&spins); /* the ring is full */
                pthread_mutex_lock(&g_lock);
                g = group_find(job.group);
                const int dead = !g || g->generation != job.generation || g->fatal;
                pthread_mutex_unlock(&g_lock);
                if (dead) {
                    ret = -ECANCELED;
                    break;
                }
            }
            job.number = out.seqno;
            pthread_mutex_lock(&g_lock);
            g = group_find(job.group);
            if (!ret && g && g->generation == job.generation && g->last[job.queue] < job.number)
                g->last[job.queue] = job.number;
            pthread_mutex_unlock(&g_lock);
        }
        /* Without a stream it is a sync point: done when everything before it is. */
        const struct fence fence = {.count = job.number != 0, .job = {job}};
        if (!ret) ret = do_signals(&qs.syncs, &fence);
        if (ret) return ret;
    }
    return 0;
}

static int group_state(struct drm_panthor_group_get_state *state) {
    pthread_mutex_lock(&g_lock);
    const struct group *g = group_find(state->group_handle);
    state->fatal_queues = g ? g->fatal : 0;
    state->state = state->fatal_queues ? DRM_PANTHOR_GROUP_STATE_FATAL_FAULT : 0;
    pthread_mutex_unlock(&g_lock);
    return g ? 0 : -EINVAL;
}

/* How much all programs' buffers can have together, 0 before malum_drm_open() */
uint64_t malum_drm_memory(void) {
    return g_info.memory;
}
uint64_t malum_drm_allocated(void) {
    return atomic_load(&g_allocated);
}

/* MALUM_GPU_LIMIT: bytes for this process, to test what happens without memory */
static int over_limit(uint64_t bytes) {
    static _Atomic uint64_t limit;
    if (!atomic_load(&limit)) {
        const char *text = getenv("MALUM_GPU_LIMIT");
        const uint64_t most = text ? strtoull(text, NULL, 0) : 0;
        atomic_store(&limit, most ? most : UINT64_MAX);
    }
    return bytes + malum_drm_allocated() > atomic_load(&limit);
}

static int ioctl_panthor(unsigned long request, void *arg) {
    switch (request) {
    case DRM_IOCTL_PANTHOR_DEV_QUERY:
        return dev_query(arg);
    case DRM_IOCTL_PANTHOR_VM_CREATE: {
        struct drm_panthor_vm_create *a = arg;
        struct mali_vm vm = {0, 0, a->user_va_range};
        const int ret = call(MALI_VM_CREATE, &vm, sizeof vm, &vm, sizeof vm);
        a->id = vm.handle;
        a->user_va_range = vm.user_va_range;
        return ret;
    }
    case DRM_IOCTL_PANTHOR_VM_DESTROY:
        return call_handle(MALI_VM_DESTROY, ((struct drm_panthor_vm_destroy *)arg)->id);
    case DRM_IOCTL_PANTHOR_VM_BIND:
        return vm_bind(arg);
    case DRM_IOCTL_PANTHOR_VM_GET_STATE:
        ((struct drm_panthor_vm_get_state *)arg)->state = DRM_PANTHOR_VM_STATE_USABLE;
        return 0;
    case DRM_IOCTL_PANTHOR_BO_CREATE: {
        struct drm_panthor_bo_create *a = arg;
        const int cached = (a->flags & DRM_PANTHOR_BO_WB_MMAP) != 0;
        struct mali_bo bo = {0, cached ? MALI_BO_CACHED : 0, a->size};
        if (over_limit(a->size)) return -ENOMEM;
        const int ret = call(MALI_BO_CREATE, &bo, sizeof bo, &bo, sizeof bo);
        if (ret) return ret;
        a->handle = handle_new(bo.handle);
        a->size = bo.size;
        if (!a->handle) return -ENOMEM;
        atomic_store(&g_cached[a->handle], (uint8_t)cached);
        g_bytes[a->handle] = a->size;
        atomic_fetch_add(&g_allocated, a->size);
        return 0;
    }
    case DRM_IOCTL_PANTHOR_BO_MMAP_OFFSET: {
        struct drm_panthor_bo_mmap_offset *a = arg;
        const int cached = a->handle < MAX_BUFFERS && atomic_load(&g_cached[a->handle]);
        a->offset = (uint64_t)(a->handle | (cached ? CACHED_OFFSET : 0)) << 12;
        return 0;
    }
    case DRM_IOCTL_PANTHOR_BO_QUERY_INFO: { /* asked for imported buffers only */
        struct drm_panthor_bo_query_info *a = arg;
        a->extra_flags = DRM_PANTHOR_BO_IS_IMPORTED;
        a->create_flags = 0;
        return 0;
    }
    case DRM_IOCTL_PANTHOR_BO_SET_LABEL: /* a name for debugfs, which macOS does not have */
        return 0;
    case DRM_IOCTL_PANTHOR_SET_USER_MMIO_OFFSET:
        return ((struct drm_panthor_set_user_mmio_offset *)arg)->offset == DRM_PANTHOR_USER_MMIO_OFFSET
                   ? 0
                   : -EINVAL;
    case DRM_IOCTL_PANTHOR_GROUP_CREATE:
        return group_create(arg);
    case DRM_IOCTL_PANTHOR_GROUP_DESTROY:
        return group_destroy(((struct drm_panthor_group_destroy *)arg)->group_handle);
    case DRM_IOCTL_PANTHOR_GROUP_SUBMIT:
        return group_submit(arg);
    case DRM_IOCTL_PANTHOR_GROUP_GET_STATE:
        return group_state(arg);
    case DRM_IOCTL_PANTHOR_TILER_HEAP_CREATE: {
        struct drm_panthor_tiler_heap_create *a = arg;
        const uint32_t most = a->max_chunks < 256 ? a->max_chunks : 256; /* what the service keeps track of */
        const struct mali_heap_create in = {a->vm_id, a->initial_chunk_count, a->chunk_size, most};
        struct mali_heap heap = {0};
        if (over_limit((uint64_t)a->initial_chunk_count * a->chunk_size)) return -ENOMEM;
        const int ret = call(MALI_HEAP_CREATE, &in, sizeof in, &heap, sizeof heap);
        a->handle = heap.handle;
        a->tiler_heap_ctx_gpu_va = heap.ctx_va;
        a->first_heap_chunk_gpu_va = heap.first_chunk_va;
        return ret;
    }
    case DRM_IOCTL_PANTHOR_TILER_HEAP_DESTROY:
        return call_handle(MALI_HEAP_DESTROY, ((struct drm_panthor_tiler_heap_destroy *)arg)->handle);
    default:
        return -ENOTTY;
    }
}

int drmIoctl(int fd, unsigned long request, void *arg) {
    (void)fd;
    return result(ioctl_panthor(request, arg)) ? -1 : 0;
}

int drmCloseBufferHandle(int fd, uint32_t handle) {
    (void)fd;
    pthread_mutex_lock(&g_surface_lock);
    if (handle < MAX_BUFFERS) {
        g_surface_of[handle] = 0;
        atomic_fetch_sub(&g_allocated, g_bytes[handle]); /* 0 for imported memory */
        g_bytes[handle] = 0;
    }
    const int ret = handle_close(handle);
    pthread_mutex_unlock(&g_surface_lock);
    return result(ret) ? -1 : 0;
}

int drmGetCap(int fd, uint64_t capability, uint64_t *value) {
    (void)fd;
    *value = capability == DRM_CAP_SYNCOBJ || capability == DRM_CAP_SYNCOBJ_TIMELINE;
    return 0;
}

/* 1.7 has cached CPU mappings. Mesa keeps them coherent itself; DRM_IOCTL_PANTHOR_BO_SYNC is not there. */
drmVersionPtr drmGetVersion(int fd) {
    drmVersionPtr v = is_drm_fd(fd) ? calloc(1, sizeof *v) : NULL;
    if (!v) return NULL;
    v->version_major = 1;
    v->version_minor = 7;
    v->name = strdup("panthor");
    v->date = strdup("0");
    v->desc = strdup("MalumMali");
    if (!v->name || !v->date || !v->desc) {
        drmFreeVersion(v);
        return NULL;
    }
    v->name_len = (int)strlen(v->name);
    v->date_len = (int)strlen(v->date);
    v->desc_len = (int)strlen(v->desc);
    return v;
}

void drmFreeVersion(drmVersionPtr v) {
    if (!v) return;
    free(v->name);
    free(v->date);
    free(v->desc);
    free(v);
}
