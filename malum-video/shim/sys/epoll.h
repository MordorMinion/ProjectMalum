/* of malum-video/shim: not there on macOS, and only MPP's command line and timers want it */
#pragma once
#include <errno.h>
#include <stdint.h>
#include "eventfd.h"
struct epoll_event {
    uint32_t events;
    union {
        void *ptr;
        int fd;
    } data;
};
enum { EPOLLIN = 1, EPOLL_CTL_ADD = 1, EPOLLET = 1 << 30 };
static inline int epoll_create(int size) {
    (void)size;
    errno = ENOSYS;
    return -1;
}
static inline int epoll_ctl(int fd, int what, int other, struct epoll_event *event) {
    (void)fd, (void)what, (void)other, (void)event;
    errno = ENOSYS;
    return -1;
}
static inline int epoll_wait(int fd, struct epoll_event *events, int most, int timeout) {
    (void)fd, (void)events, (void)most, (void)timeout;
    errno = ENOSYS;
    return -1;
}
