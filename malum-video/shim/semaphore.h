/* POSIX semaphores within a process. macOS has the functions, but its sem_init() only fails (ENOSYS), and sem_wait() then does not wait.
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#include <dispatch/dispatch.h>

typedef struct {
    dispatch_semaphore_t semaphore;
} sem_t;

static inline int sem_init(sem_t *s, int shared, unsigned value) {
    (void)shared;
    s->semaphore =
        dispatch_semaphore_create(0); /* one that is freed below its first value ends the program */
    for (unsigned i = 0; s->semaphore && i < value; i++)
        dispatch_semaphore_signal(s->semaphore);
    return s->semaphore ? 0 : -1;
}
static inline int sem_post(sem_t *s) {
    dispatch_semaphore_signal(s->semaphore);
    return 0;
}
static inline int sem_wait(sem_t *s) {
    return dispatch_semaphore_wait(s->semaphore, DISPATCH_TIME_FOREVER) ? -1 : 0;
}
static inline int sem_destroy(sem_t *s) {
    dispatch_release(s->semaphore);
    s->semaphore = 0;
    return 0;
}
