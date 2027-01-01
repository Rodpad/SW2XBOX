/* SW2XBOX: the thread stop in headless/source/compat.c (sw2_threads_stop), on this computer:
 * run_host_tests.sh appends that file's thread section to this prelude. */
#include <stdbool.h>
#include <errno.h>
#include <stdio.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>
#define svcSleepThread(ns) usleep((ns)/1000)
#define __real_pthread_create pthread_create
#define __real_pthread_cond_wait pthread_cond_wait
#define __real_pthread_cond_timedwait pthread_cond_timedwait
#define __real_usleep usleep
#define __real_nanosleep nanosleep
#define __real_pthread_mutex_lock pthread_mutex_lock
#include <semaphore.h>
#define __real_sem_wait sem_wait
#define nc_log(t, ...) (printf(__VA_ARGS__), puts(""))
/* the per-thread CPU time (r183) and the timed semaphore wait (r184): Horizon-only, stubbed */
#include <stdint.h>
#include <stdlib.h>
typedef uint64_t u64;
typedef uint32_t Handle;
typedef uint32_t Result;
#define R_SUCCEEDED(r) ((r) == 0)
#define InfoType_ThreadTickCount 25
#define TickCountInfo_Total UINT64_MAX
static inline Handle threadGetCurHandle(void) { return 1; }
static inline Result svcGetInfo(u64 *v, int t, Handle h, u64 s) { (void)t; (void)h; (void)s; *v = 0; return 1; }
static inline bool envIsSyscallHinted(int n) { (void)n; return false; }
static inline u64 armGetSystemTick(void) { return 0; }
static inline int sem_timedwait_stub(sem_t *s, const struct timespec *t) { (void)s; (void)t; errno = ENOSYS; return -1; }
#define sem_timedwait sem_timedwait_stub
