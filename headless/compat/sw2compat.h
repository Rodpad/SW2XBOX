/*
 * SW2XBOX: what hakuX's native core takes from Linux/bionic that newlib/libnx on
 * Horizon lacks. Force-included (-include sw2compat.h) in every hakuX source.
 */
#ifndef SW2XBOX_COMPAT_H
#define SW2XBOX_COMPAT_H
#if defined(__SWITCH__)
#include <stdint.h>
#include <time.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CLOCK_MONOTONIC_COARSE
#define CLOCK_MONOTONIC_COARSE CLOCK_MONOTONIC
#endif
#ifndef CLOCK_BOOTTIME
#define CLOCK_BOOTTIME CLOCK_MONOTONIC
#endif
#ifndef UTIME_OMIT
#define UTIME_OMIT ((1l << 30) - 2l)
#endif
#ifndef UTIME_NOW
#define UTIME_NOW ((1l << 30) - 1l)
#endif
#ifndef TIMER_ABSTIME
#define TIMER_ABSTIME 1
#endif

/* One process; threads are told apart by their libnx handle. */
pid_t sw2_gettid(void);
#define gettid sw2_gettid
int sw2_clock_nanosleep(clockid_t clk, int flags, const struct timespec *req, struct timespec *rem);
#define clock_nanosleep sw2_clock_nanosleep
/* Thread names are for debuggers: none here. */
#define pthread_setname_np(t, n) ((void)(t), (void)(n), 0)

#ifdef __cplusplus
}
#endif
#endif
#endif
