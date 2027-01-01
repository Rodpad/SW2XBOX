/*
 * SW2XBOX headless: the Linux calls hakuX's core makes that newlib/libnx lack
 * (compat/sw2compat.h).
 */
#include <switch.h>
#include <stdalign.h>
#include <stdio.h>
#include <errno.h>
#include <stdbool.h>
#include <time.h>
#include <sys/types.h>

pid_t sw2_gettid(void)
{
    /* the thread's libnx handle: distinct per live thread, which is all hakuX asks */
    return (pid_t)threadGetCurHandle();
}

int sw2_clock_nanosleep(clockid_t clk, int flags, const struct timespec *req, struct timespec *rem)
{
    (void)rem;
    extern void sw2_thread_check(void);
    sw2_thread_check();
    struct timespec now;
    int64_t ns;
    /* newlib's TIMER_ABSTIME is 4: testing bit 0 took every absolute sleep (vblank, AC97)
     * for a relative one of the uptime, and those threads never woke */
    if (flags & TIMER_ABSTIME) {
        clock_gettime(clk, &now);
        ns = (int64_t)(req->tv_sec - now.tv_sec) * 1000000000ll + (req->tv_nsec - now.tv_nsec);
    } else {
        ns = (int64_t)req->tv_sec * 1000000000ll + req->tv_nsec;
    }
    /* in steps of at most 50 ms, so a thread stop is seen soon */
    while (ns > 0) {
        const int64_t step = ns > 50000000ll ? 50000000ll : ns;
        svcSleepThread(step);
        ns -= step;
        sw2_thread_check();
    }
    sw2_thread_check();
    return 0;
}

/*
 * hakuX's device threads (clock, vblank, USB, APU, I/O, ...) are detached and never end:
 * on Android the process does. An NRO runs inside hbloader's process, and the next NRO
 * (back to hbmenu, or the agent's next load) is mapped where this one was, so a thread
 * left running would run someone else's code. Every thread made with pthread_create
 * (linked with --wrap) is tracked; sw2_threads_stop() makes each one exit
 * (pthread_exit) at its next wait or sleep, waking those blocked on a condition.
 */
#include <pthread.h>
#include <semaphore.h>
#include <stdlib.h>
#include <unistd.h>

int __real_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
int __real_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m);
int __real_pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *ts);
int __real_usleep(useconds_t us);
int __real_nanosleep(const struct timespec *req, struct timespec *rem);
int __real_pthread_mutex_lock(pthread_mutex_t *m);

#define SW2_MAX_THREADS 48
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static bool g_tused[SW2_MAX_THREADS];
static pthread_cond_t *g_twait[SW2_MAX_THREADS];
static void *(*g_tfn[SW2_MAX_THREADS])(void *); /* each one's start function, for the log */
static int g_tlive, g_tmade;
int sw2_thread_count(void) { return g_tlive; }   /* the alive line */
static volatile bool g_texit;
static __thread int t_slot = -1;

typedef struct {
    void *(*fn)(void *);
    void *arg;
    int slot;
} Tramp;

/* Per-thread CPU time for the alive line (svcGetInfo ThreadTickCount, only when hinted): each
 * pthread's handle by slot, plus named libnx threads (main, guest CPU) that register themselves. */
static Handle g_thandle[SW2_MAX_THREADS];
static u64 g_tticks[SW2_MAX_THREADS];
#define SW2_NAMED 8
static struct { const char *name; Handle h; u64 ticks; } g_named[SW2_NAMED];
static int g_nnamed;

void sw2_thread_name_self(const char *name)
{
    pthread_mutex_lock(&g_tmu);
    if (g_nnamed < SW2_NAMED) {
        g_named[g_nnamed].name = name;
        g_named[g_nnamed].h = threadGetCurHandle();
        g_named[g_nnamed].ticks = 0;
        g_nnamed++;
    }
    pthread_mutex_unlock(&g_tmu);
}

static u64 t_ticks(Handle h)
{
    u64 v = 0;
    return R_SUCCEEDED(svcGetInfo(&v, InfoType_ThreadTickCount, h, TickCountInfo_Total)) ? v : 0;
}

/* "threads cpu: name 63% fnoffset 12% ..." for threads over 1% since the last call; main is the
 * address of main(), the base for a pthread's entry (symbolise: addr2line -e the .elf). Empty when
 * svcGetInfo isn't granted. */
void sw2_threads_cpu(char *out, size_t n, void *main_fn)
{
    static u64 last_tick;
    out[0] = 0;
    if (!envIsSyscallHinted(0x29)) {
        return;
    }
    const u64 now = armGetSystemTick();
    const u64 span = last_tick ? now - last_tick : 0;
    last_tick = now;
    size_t k = (size_t)snprintf(out, n, "threads cpu:");
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_nnamed && k < n; i++) {
        const u64 t = t_ticks(g_named[i].h), d = t >= g_named[i].ticks ? t - g_named[i].ticks : 0;   /* 0: gone (its handle closed), or a new thread in the place */
        g_named[i].ticks = t;
        if (span && d * 100 >= span) {
            k += (size_t)snprintf(out + k, n - k, " %s %llu%%", g_named[i].name, (unsigned long long)(d * 100 / span));
        }
    }
    for (int i = 0; i < SW2_MAX_THREADS && k < n; i++) {
        if (!g_tused[i] || !g_thandle[i]) {
            continue;
        }
        const u64 t = t_ticks(g_thandle[i]), d = t >= g_tticks[i] ? t - g_tticks[i] : 0;   /* 0: gone (its handle closed), or a new thread in the place */
        g_tticks[i] = t;
        if (span && d * 100 >= span) {
            k += (size_t)snprintf(out + k, n - k, " fn%+lld %llu%%", (long long)((char *)(void *)g_tfn[i] - (char *)main_fn),
                                  (unsigned long long)(d * 100 / span));
        }
    }
    pthread_mutex_unlock(&g_tmu);
}

static void t_leave(void)
{
    pthread_mutex_lock(&g_tmu);
    g_thandle[t_slot] = 0;
    g_tticks[t_slot] = 0;
    g_tused[t_slot] = false;
    g_twait[t_slot] = NULL;
    g_tlive--;
    pthread_mutex_unlock(&g_tmu);
    t_slot = -1;
}

static void t_check(void)
{
    if (t_slot >= 0 && __atomic_load_n(&g_texit, __ATOMIC_ACQUIRE)) {
        t_leave();
        pthread_exit(NULL);
    }
}

/* At a condition wait: the thread holds the condition's mutex, which other threads take:
 * released before the thread ends. */
static void t_check_unlock(pthread_mutex_t *m)
{
    if (t_slot >= 0 && __atomic_load_n(&g_texit, __ATOMIC_ACQUIRE)) {
        pthread_mutex_unlock(m);
        t_leave();
        pthread_exit(NULL);
    }
}

static void *t_start(void *p)
{
    Tramp tr = *(Tramp *)p;
    free(p);
    t_slot = tr.slot;
    __atomic_store_n(&g_thandle[tr.slot], threadGetCurHandle(), __ATOMIC_RELEASE);
    void *r = tr.fn(tr.arg);
    if (t_slot >= 0) {
        t_leave();
    }
    return r;
}

int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg)
{
    Tramp *tr = malloc(sizeof(*tr));
    if (!tr) {
        return EAGAIN;
    }
    pthread_mutex_lock(&g_tmu);
    int slot = -1;
    for (int i = 0; i < SW2_MAX_THREADS && slot < 0; i++) {
        slot = g_tused[i] ? -1 : i;
    }
    if (slot < 0 || g_texit) {
        pthread_mutex_unlock(&g_tmu);
        free(tr);
        return EAGAIN;
    }
    g_tused[slot] = true;
    g_tfn[slot] = fn;
    g_tlive++;
    g_tmade++;
    pthread_mutex_unlock(&g_tmu);
    *tr = (Tramp){fn, arg, slot};
    /* hakuX's threads expect Linux's 8 MiB stacks; libnx's default is 128 KiB, and a thread
     * made without a size (vblank, AC97, USB, NIC, the HLE timers) overflowed once it ran
     * the HLE GPU's code. At least 4 MiB each. */
    pthread_attr_t own;
    size_t ss = 0;
    if (!a || pthread_attr_getstacksize(a, &ss) != 0 || ss < (4u << 20)) {
        pthread_attr_init(&own);
        if (a) {
            int ds = 0;
            if (pthread_attr_getdetachstate(a, &ds) == 0) {
                pthread_attr_setdetachstate(&own, ds);
            }
        }
        pthread_attr_setstacksize(&own, 4u << 20);
        a = &own;
    }
    const int rc = __real_pthread_create(t, a, t_start, tr);
    if (a == &own) {
        pthread_attr_destroy(&own);
    }
    if (rc) {
        pthread_mutex_lock(&g_tmu);
        g_tused[slot] = false;
        g_tlive--;
        g_tmade--;
        pthread_mutex_unlock(&g_tmu);
        free(tr);
    }
    return rc;
}

int __wrap_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m)
{
    if (t_slot < 0) {
        return __real_pthread_cond_wait(c, m);
    }
    t_check_unlock(m);
    __atomic_store_n(&g_twait[t_slot], c, __ATOMIC_RELEASE);
    const int r = __real_pthread_cond_wait(c, m);
    __atomic_store_n(&g_twait[t_slot], NULL, __ATOMIC_RELEASE);
    t_check_unlock(m);
    return r;
}

int __wrap_pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *ts)
{
    if (t_slot < 0) {
        return __real_pthread_cond_timedwait(c, m, ts);
    }
    t_check_unlock(m);
    __atomic_store_n(&g_twait[t_slot], c, __ATOMIC_RELEASE);
    const int r = __real_pthread_cond_timedwait(c, m, ts);
    __atomic_store_n(&g_twait[t_slot], NULL, __ATOMIC_RELEASE);
    t_check_unlock(m);
    return r;
}

/* A tracked thread that waits for a lock whose holder has ended would wait for ever: on a
 * tracked thread a busy lock is tried again every 50 us, and the thread ends there once
 * sw2_threads_stop has been called. */
int __wrap_pthread_mutex_lock(pthread_mutex_t *m)
{
    if (t_slot < 0) {
        return __real_pthread_mutex_lock(m);
    }
    /* r184: most holders let go within microseconds, so first a short run of tries that only yield
     * (the 50 us sleep after the first miss added latency to every contended hand-off between the
     * GPU threads); SW2XBOX_POLLWAIT=1 brings back the plain 50 us poll. */
    static int spin_env = -1;
    int spin = __atomic_load_n(&spin_env, __ATOMIC_RELAXED);
    if (spin < 0) {
        spin = getenv("SW2XBOX_POLLWAIT") ? 0 : 64;
        __atomic_store_n(&spin_env, spin, __ATOMIC_RELAXED);
    }
    for (unsigned n = 0;; n++) {
        const int r = pthread_mutex_trylock(m);
        if (r != EBUSY) {
            return r;
        }
        t_check();
        svcSleepThread(n < (unsigned)spin ? 0 : 50000);   /* 0: yield to a ready thread on this core */
    }
}

/* sem_wait on a tracked thread: newlib's never returns to a stop (hakuX's
 * push-buffer decoder sleeps in one). Polled: 50 us steps for the first
 * 10 ms (a kick soon after a pass), then 0.5 ms. */
int __real_sem_wait(sem_t *s);
int __wrap_sem_wait(sem_t *s)
{
    if (t_slot < 0) {
        return __real_sem_wait(s);
    }
    /* r184: a timed wait in 2 ms slices wakes at the post itself (the poll slept up to 50 us, then
     * 0.5 ms, between a kick and the decoder seeing it) and still sees a stop within 2 ms. If the
     * timed wait ever fails otherwise than by timing out, or with SW2XBOX_POLLWAIT=1, the poll. */
    static int timed = -1;
    if (__atomic_load_n(&timed, __ATOMIC_RELAXED) < 0) {
        __atomic_store_n(&timed, getenv("SW2XBOX_POLLWAIT") ? 0 : 1, __ATOMIC_RELAXED);
    }
    while (__atomic_load_n(&timed, __ATOMIC_RELAXED)) {
        if (sem_trywait(s) == 0) {
            return 0;
        }
        t_check();
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 2000000;
        if (ts.tv_nsec >= 1000000000) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000;
        }
        if (sem_timedwait(s, &ts) == 0) {
            return 0;
        }
        if (errno != ETIMEDOUT && errno != EINTR) {
            __atomic_store_n(&timed, 0, __ATOMIC_RELAXED);   /* not supported as expected: poll */
        }
    }
    for (unsigned n = 0;; n++) {
        if (sem_trywait(s) == 0) {
            return 0;
        }
        t_check();
        svcSleepThread(n < 200 ? 50000 : 500000);
    }
}

int __wrap_usleep(useconds_t us)
{
    t_check();
    const int r = __real_usleep(us);
    t_check();
    return r;
}

int __wrap_nanosleep(const struct timespec *req, struct timespec *rem)
{
    t_check();
    const int r = __real_nanosleep(req, rem);
    t_check();
    return r;
}

/* Ends every tracked thread; how many are left after timeout_ms (0: all gone). */
int sw2_threads_stop(unsigned timeout_ms, int *made)
{
    __atomic_store_n(&g_texit, true, __ATOMIC_RELEASE);
    for (unsigned waited = 0;; waited += 10) {
        pthread_mutex_lock(&g_tmu);
        const int live = g_tlive;
        if (made) {
            *made = g_tmade;
        }
        for (int i = 0; i < SW2_MAX_THREADS; i++) {
            pthread_cond_t *c = __atomic_load_n(&g_twait[i], __ATOMIC_ACQUIRE);
            if (c) {
                pthread_cond_broadcast(c);
            }
        }
        pthread_mutex_unlock(&g_tmu);
        if (!live || waited >= timeout_ms) {
            if (live) {
                extern void nc_log(const char *tag, const char *fmt, ...);
                pthread_mutex_lock(&g_tmu);
                for (int i = 0; i < SW2_MAX_THREADS; i++) {
                    if (g_tused[i]) {
                        nc_log("sw2xbox", "  still running: thread %d, started at %p%s", i, (void *)g_tfn[i],
                               g_twait[i] ? " (in a condition wait)" : "");
                    }
                }
                pthread_mutex_unlock(&g_tmu);
            }
            return live;
        }
        svcSleepThread(10000000ll);
    }
}

void sw2_thread_check(void)
{
    t_check();
}

/* A host crash: Horizon hands it to libnx's exception entry when the loader
 * allows user exception handlers. The registers go to crash.txt (raw fs
 * calls only), then the app ends as before. PCs are relative to main(). */
extern int main(int argc, char **argv);
alignas(16) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
    char b[1400];
    int n = snprintf(b, sizeof(b), "crash: desc %x esr %x far %llx\npc %llx lr %llx sp %llx fp %llx\nmain %p (pc - main %llx, lr - main %llx)\n",
                     ctx->error_desc, ctx->esr, (unsigned long long)ctx->far.x, (unsigned long long)ctx->pc.x,
                     (unsigned long long)ctx->lr.x, (unsigned long long)ctx->sp.x, (unsigned long long)ctx->fp.x,
                     (void *)main, (unsigned long long)(ctx->pc.x - (u64)main), (unsigned long long)(ctx->lr.x - (u64)main));
    for (int i = 0; i < 29 && n < (int)sizeof(b) - 40; i++) {
        n += snprintf(b + n, sizeof(b) - n, "x%d %llx%s", i, (unsigned long long)ctx->cpu_gprs[i].x, i % 4 == 3 ? "\n" : " ");
    }
    n += snprintf(b + n, sizeof(b) - n, "\n");
    FILE *f = fopen("sdmc:/switch/sw2xbox/crash.txt", "w");
    if (f) {
        fwrite(b, 1, n, f);
        fclose(f);
    }
    svcExitProcess();
}

/* Bring-up: an abort, a failed assert or a libnx abort ends the app with no exception
 * handler under kaiHEN; say where on the card first. */
extern void __real_abort(void) __attribute__((noreturn));
extern void __real___assert_func(const char *, int, const char *, const char *) __attribute__((noreturn));
extern void __real_diagAbortWithResult(Result) __attribute__((noreturn));
extern void nc_log(const char *tag, const char *fmt, ...);
extern void hl_log_flush(void);
extern bool hl_log_is_open(void);
extern int main(int argc, char **argv);
void __wrap_abort(void)
{
    nc_log("sw2xbox", "ABORT from %p (main %p)", __builtin_return_address(0), (void *)main);
    svcSleepThread(300000000ll);
    __real_abort();
}
void __wrap___assert_func(const char *file, int line, const char *fn, const char *expr)
{
    nc_log("sw2xbox", "ASSERT %s:%d %s: %s (from %p, main %p)", file, line, fn ? fn : "", expr, __builtin_return_address(0),
           (void *)main);
    svcSleepThread(300000000ll);
    __real___assert_func(file, line, fn, expr);
}
void __wrap_diagAbortWithResult(Result rc)
{
    nc_log("sw2xbox", "LIBNX ABORT rc %x from %p (main %p)", rc, __builtin_return_address(0), (void *)main);
    svcSleepThread(300000000ll);
    __real_diagAbortWithResult(rc);
}
#ifdef SW2XBOX_VIDEO
/* The other ways out, for a run that ends with no word of why (the driver's, a library's, main's return: after the
 * log is closed, so not in it). */
extern void __real_exit(int) __attribute__((noreturn));
extern void __real__exit(int) __attribute__((noreturn));
extern Result __real_svcBreak(u32, uintptr_t, uintptr_t);
void __wrap_exit(int code)
{
    if (hl_log_is_open()) {         /* after main closed the log: no sockets left (r175) */
        nc_log("sw2xbox", "EXIT %d from %p (main %p)", code, __builtin_return_address(0), (void *)main);
        hl_log_flush();
    }
    __real_exit(code);
}
void __wrap__exit(int code)
{
    if (hl_log_is_open()) {         /* after main closed the log: no sockets left (r175) */
        nc_log("sw2xbox", "_EXIT %d from %p (main %p)", code, __builtin_return_address(0), (void *)main);
        hl_log_flush();
    }
    __real__exit(code);
}
Result __wrap_svcBreak(u32 reason, uintptr_t a, uintptr_t b)
{
    if (hl_log_is_open()) {
        nc_log("sw2xbox", "BREAK %x %lx %lx from %p (main %p)", reason, (unsigned long)a, (unsigned long)b,
               __builtin_return_address(0), (void *)main);
    }
    svcSleepThread(300000000ll);
    return __real_svcBreak(reason, a, b);
}
#endif

/* Bring-up (r59): an allocation that fails, or a big one, said on the card (the process
 * runs with a few MiB to spare) */
extern void *__real_malloc(size_t), *__real_calloc(size_t, size_t), *__real_realloc(void *, size_t);
extern void *__real_memalign(size_t, size_t), *__real_aligned_alloc(size_t, size_t);
extern int __real_posix_memalign(void **, size_t, size_t);
static __thread int g_in_alloc_log;
extern void hl_log_raw_sync(const char *s, size_t n);
static char *put_str(char *o, const char *s) { while (*s) *o++ = *s++; return o; }
static char *put_hex(char *o, uint64_t v)
{
    o = put_str(o, "0x");
    int sh = 60;
    while (sh > 0 && !((v >> sh) & 15)) sh -= 4;
    for (; sh >= 0; sh -= 4) *o++ = "0123456789abcdef"[(v >> sh) & 15];
    return o;
}
static void alloc_note(const char *what, size_t n, void *p, void *from)
{
    if (!p) {   /* failed: said on the card at once, without allocating (no printf), fsynced */
        char b[160], *o = b;
        o = put_str(o, "[ alloc  ] sw2xbox: ALLOCATION FAILED: ");
        o = put_str(o, what);
        o = put_str(o, "(");
        o = put_hex(o, n);
        o = put_str(o, " bytes) from ");
        o = put_hex(o, (uintptr_t)from);
        o = put_str(o, " (main ");
        o = put_hex(o, (uintptr_t)(void *)main);
        o = put_str(o, ")\n");
        hl_log_raw_sync(b, (size_t)(o - b));
        return;
    }
    if (n < (8u << 20) || g_in_alloc_log) {
        return;
    }
    g_in_alloc_log = 1;
    nc_log("sw2xbox", "%s(%zu) = %p from %p (main %p)", what, n, p, from, (void *)main);
    g_in_alloc_log = 0;
}
void *__wrap_malloc(size_t n) { void *p = __real_malloc(n); alloc_note("malloc", n, p, __builtin_return_address(0)); return p; }
void *__wrap_calloc(size_t a, size_t b) { void *p = __real_calloc(a, b); alloc_note("calloc", a * b, p, __builtin_return_address(0)); return p; }
void *__wrap_realloc(void *o, size_t n) { void *p = __real_realloc(o, n); alloc_note("realloc", n, n ? p : (void *)1, __builtin_return_address(0)); return p; }
void *__wrap_memalign(size_t a, size_t n) { void *p = __real_memalign(a, n); alloc_note("memalign", n, p, __builtin_return_address(0)); return p; }
void *__wrap_aligned_alloc(size_t a, size_t n) { void *p = __real_aligned_alloc(a, n); alloc_note("aligned_alloc", n, p, __builtin_return_address(0)); return p; }
int __wrap_posix_memalign(void **o, size_t a, size_t n)
{
    const int r = __real_posix_memalign(o, a, n);
    alloc_note("posix_memalign", n, r ? NULL : *o, __builtin_return_address(0));
    return r;
}
