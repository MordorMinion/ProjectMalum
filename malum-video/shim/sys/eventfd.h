/* of malum-video/shim: not there on macOS, and only MPP's command line and timers want it */
#pragma once
#include <errno.h>
static inline int eventfd(unsigned value, int flags) {
    (void)value, (void)flags;
    errno = ENOSYS;
    return -1;
}
