/* of malum-video/shim: not there on macOS, and only MPP's command line and timers want it */
#pragma once
#include <errno.h>
#include <time.h>
struct itimerspec {
    struct timespec it_interval, it_value;
};
static inline int timerfd_create(int clock, int flags) {
    (void)clock, (void)flags;
    errno = ENOSYS;
    return -1;
}
static inline int timerfd_settime(int fd, int flags, const struct itimerspec *to, struct itimerspec *old) {
    (void)fd, (void)flags, (void)to, (void)old;
    errno = ENOSYS;
    return -1;
}
