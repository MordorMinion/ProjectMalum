/* What MPP takes for granted from Linux, before all of its files (build_mpp.sh, -include). SPDX-License-Identifier: MIT */
#pragma once
#include <errno.h>
#include <pthread.h>
#include <time.h>
#define CLOCK_REALTIME_COARSE CLOCK_REALTIME
/* macOS can only name the thread that calls. */
static inline int malum_set_name(pthread_t thread, const char *name) {
    return pthread_equal(thread, pthread_self()) ? pthread_setname_np(name) : 0;
}
#define pthread_setname_np(thread, name) malum_set_name(thread, name)

/* Memory without a name, which MPP maps twice in a row for its ring of HEVC data */
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#define MFD_CLOEXEC 1u
static inline int memfd_create(const char *name, unsigned flags) {
    static int number;
    char unique[32];
    (void)name, (void)flags;
    snprintf(unique, sizeof unique, "/malum.%d.%d", getpid(), __atomic_add_fetch(&number, 1, __ATOMIC_RELAXED));
    const int fd = shm_open(unique, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) shm_unlink(unique);
    return fd;
}
