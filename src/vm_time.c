// clock_gettime / clock_getres, which newlib doesn't provide for this target.
// Declared for programs by include/picovm_posix.h.

#include <errno.h>
#include <sys/time.h>
#include "picovm_posix.h"
#include "pico/time.h"

int clock_gettime(clockid_t clock_id, struct timespec *tp) {
    if (clock_id == CLOCK_REALTIME) {
        struct timeval tv;
        gettimeofday(&tv, NULL);                   // the SDK's, settimeofday-able
        tp->tv_sec = tv.tv_sec;
        tp->tv_nsec = tv.tv_usec * 1000;
        return 0;
    }
    if (clock_id == CLOCK_MONOTONIC) {
        uint64_t us = time_us_64();
        tp->tv_sec = (time_t)(us / 1000000);
        tp->tv_nsec = (long)(us % 1000000) * 1000;
        return 0;
    }
    errno = EINVAL;
    return -1;
}

int clock_getres(clockid_t clock_id, struct timespec *res) {
    if (clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC) {
        errno = EINVAL;
        return -1;
    }
    if (res) {
        res->tv_sec = 0;
        res->tv_nsec = 1000;
    }
    return 0;
}
