/* Stands in for libdrm's xf86drm.h when Mesa's panfrost is built for macOS: the functions of ../malum_drm_mali.c, with
 * the signatures of libdrm. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "drm-uapi/drm.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Open the GPU: a descriptor for Mesa to use as its DRM fd, or -1 with errno set. */
int malum_drm_open(void);
/* macOS shares images as IOSurfaces. drmPrimeFDToHandle() takes a surface's number (IOSurfaceGetID) in place of a dma-buf's
 * descriptor; the kernel lets it through if the process named here, the client's, made or uses that surface. */
void malum_drm_surface_owner(uint32_t pid);
/* Its size, for a handle from drmPrimeFDToHandle() */
uint64_t malum_drm_surface_size(uint32_t handle);
/* The bytes of all buffers this process has now, without imported ones */
uint64_t malum_drm_allocated(void);
uint64_t malum_drm_memory(void);

/* `call` is called before each piece of work goes to the GPU, on the thread that submits it. */
void malum_drm_before_submit(void (*call)(void));
/* The GPU begins (1) or ends (0) to write to the IOSurface with that number, for whoever waits in the other one, in any
 * program; 2: begins, but only if the display has shown it lately, which then waits before it shows it again. 0, or -1 when
 * the kernel does not take it. */
int malum_drm_surface_writing(uint32_t surface, int step);
int malum_drm_surfaces_wait(const uint32_t *surfaces, unsigned count, unsigned timeout_us);
/* Was the work that this sync object (not a timeline) waited for lost, and not finished? */
int malum_drm_syncobj_lost(uint32_t handle);
/* A new sync object that waits for what `from` waits for now: a sync file, without three system calls for its descriptor */
int malum_drm_syncobj_copy(int fd, uint32_t from, uint32_t *copy);
/* Memory of this process for drmPrimeFDToHandle(): a number to use once in place of a dmabuf's descriptor, or -1 and errno.
 * malum_drm_memory_handle: the handle that it stands for */
int malum_drm_import_memory(void *memory, size_t size, int read_only);
uint32_t malum_drm_memory_handle(int number);

typedef struct _drmVersion {
    int version_major, version_minor, version_patchlevel;
    int name_len;
    char *name;
    int date_len;
    char *date;
    int desc_len;
    char *desc;
} drmVersion, *drmVersionPtr;
drmVersionPtr drmGetVersion(int fd);
void drmFreeVersion(drmVersionPtr version);
int drmGetCap(int fd, uint64_t capability, uint64_t *value);
int drmIoctl(int fd, unsigned long request, void *arg);
int drmCloseBufferHandle(int fd, uint32_t handle);
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd);
int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle);

int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle);
int drmSyncobjDestroy(int fd, uint32_t handle);
int drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd);
int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle);
int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd);
int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd);
int drmSyncobjWait(int fd, uint32_t *handles, unsigned num_handles, int64_t timeout_nsec, unsigned flags,
                   uint32_t *first_signaled);
int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t handle_count);
int drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t handle_count);
int drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned num_handles,
                           int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled);
int drmSyncobjTimelineSignal(int fd, const uint32_t *handles, uint64_t *points, uint32_t handle_count);
int drmSyncobjQuery(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count);
int drmSyncobjQuery2(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count, uint32_t flags);
int drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point, uint32_t src_handle,
                       uint64_t src_point, uint32_t flags);

#ifdef __cplusplus
}
#endif
