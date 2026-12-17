// POSIX declarations newlib leaves out for this target, force-included into
// programs built with picovm_program() so their source needs no changes.
// The functions are in src/vm_time.c.
#ifndef PICOVM_POSIX_H
#define PICOVM_POSIX_H

#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 4                          // newlib's value
#endif

#if !defined(_POSIX_TIMERS)
// CLOCK_REALTIME: settimeofday() time (time since boot until set);
// CLOCK_MONOTONIC: time since boot. Microsecond resolution.
int clock_gettime(clockid_t clock_id, struct timespec *tp);
int clock_getres(clockid_t clock_id, struct timespec *res);
#endif

#ifdef __cplusplus
}
#endif

#endif
