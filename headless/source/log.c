/*
 * SW2XBOX headless: the core's log (nc_log) to nxlink's stdout, when there is one,
 * and to sdmc:/switch/sw2xbox/headless.log.
 *
 * Until the guest runs (hl_log_running), each line is written through and followed
 * by a 40 ms pause, so that the last lines before a console crash reach nxlink and
 * the SD card. Then lines are buffered and flushed every 100 lines (and at stop).
 */
#include "native/core/nc.h"
#include "log.h"

#include <switch.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_file;
static bool g_stdout, g_running;
static bool g_closed;                   /* hl_log_close done: no file, no sockets */
static int g_sock = -1;
static volatile bool g_stream_retry_on;
static unsigned g_pending;
static struct timespec g_t0;

/* While the guest runs, lines go to memory and a writer thread of their own puts them on the
 * card every 200 ms: the card's writes (one took over 16 ms) no longer land on whichever thread
 * logged (the guest's, the presenter's), which held a frame once a second in the Bungie movie. */
#define WBUF (1u << 20)
static char g_wbuf[2][WBUF];
static size_t g_wlen;                   /* in g_wbuf[g_wcur] */
static int g_wcur;
static bool g_wdropped;
static Thread g_wth;
static volatile bool g_wstop, g_won;
static pthread_mutex_t g_fmu = PTHREAD_MUTEX_INITIALIZER;   /* the file (the writer, the flush) */

static void writer_drain(void)
{
    pthread_mutex_lock(&g_fmu);
    pthread_mutex_lock(&g_mu);
    const int b = g_wcur;
    const size_t n = g_wlen;
    g_wcur ^= 1;
    g_wlen = 0;
    pthread_mutex_unlock(&g_mu);
    if (n && g_file) {
        fwrite(g_wbuf[b], 1, n, g_file);
        fflush(g_file);
    }
    pthread_mutex_unlock(&g_fmu);
}

static void writer_thread(void *arg)
{
    (void)arg;
    while (!g_wstop) {
        svcSleepThread(200000000ll);
        writer_drain();
    }
}

static bool g_sync;     /* SW2XBOX_SYNCLOG: no writer thread, each line flushed to the card (crash tests) */
static void writer_start(void)
{
    if (getenv("SW2XBOX_SYNCLOG")) {
        g_sync = true;
        return;
    }
    if (g_won || !g_file) {
        return;
    }
    g_wstop = false;
    /* the lowest priority, on core 2 (the guest's on 1) */
    if (R_SUCCEEDED(threadCreate(&g_wth, writer_thread, NULL, NULL, 0x8000, 0x3B, 2))) {
        g_won = R_SUCCEEDED(threadStart(&g_wth));
        if (!g_won) {
            threadClose(&g_wth);
        }
    }
}

static void writer_stop(void)
{
    if (g_won) {
        g_wstop = true;
        threadWaitForExit(&g_wth);
        threadClose(&g_wth);
        g_won = false;
    }
    writer_drain();
}

void hl_log_open(const char *path, bool to_stdout)
{
    clock_gettime(CLOCK_MONOTONIC, &g_t0);
    g_file = fopen(path, "w");
    if (g_file) {
        setvbuf(g_file, NULL, _IOFBF, 64 * 1024);
    }
    g_stdout = to_stdout;
}

void hl_log_running(bool on)
{
    if (!on) {
        pthread_mutex_lock(&g_mu);
        g_running = false;
        pthread_mutex_unlock(&g_mu);
        writer_stop();
    } else {
        hl_log_flush();
        writer_start();                 /* none: lines written as before */
        pthread_mutex_lock(&g_mu);
        g_running = true;
        pthread_mutex_unlock(&g_mu);
    }
    hl_log_flush();
}

void hl_log_flush(void)
{
    writer_drain();
    pthread_mutex_lock(&g_mu);
    if (g_file) {
        fflush(g_file);
        fsync(fileno(g_file));
    }
    if (g_stdout) {
        fflush(stdout);
    }
    g_pending = 0;
    pthread_mutex_unlock(&g_mu);
}

void hl_log_close(void)
{
    writer_stop();
    hl_log_flush();
    pthread_mutex_lock(&g_mu);
    if (g_file) {
        fclose(g_file);
        g_file = NULL;
    }
    /* the sockets go (socketExit next): nothing may print or send on them after this,
     * the exit hooks included (r175: crt0's exit() printed to nxlink's closed socket and the
     * next-load hand-off was lost) */
    if (g_sock >= 0) {
        close(g_sock);
        g_sock = -1;
    }
    g_stream_retry_on = true;           /* and no reconnect thread */
    g_stdout = false;
    g_closed = true;
    pthread_mutex_unlock(&g_mu);
}

/* A line that must reach the card even as the process dies, from code that can't allocate (a failed
 * malloc): no formatting, no lock waited for (the failure may be inside a logging call), write + fsync. */
void hl_log_raw_sync(const char *s, size_t n)
{
    if (!g_file) {
        return;
    }
    const bool locked = pthread_mutex_trylock(&g_mu) == 0;
    if (locked) {
        fflush(g_file);
    }
    const int fd = fileno(g_file);
    (void)!write(fd, s, n);
    fsync(fd);
    if (locked) {
        pthread_mutex_unlock(&g_mu);
    }
}

bool hl_log_is_open(void)
{
    return !g_closed;
}

/* Close the run's log (readable over FTP from then on) and go on in another file. */
void hl_log_switch(const char *path)
{
    writer_stop();
    hl_log_flush();
    pthread_mutex_lock(&g_mu);
    if (g_file) {
        fclose(g_file);
    }
    g_file = fopen(path, "w");
    if (g_file) {
        setvbuf(g_file, NULL, _IOFBF, 64 * 1024);
    }
    pthread_mutex_unlock(&g_mu);
}

/* SW2XBOX_LOGSTREAM=ip:port (a request's env): every line also goes out over TCP to that address
 * as it's logged, unbuffered, like nxlink's stdout, so an agent-loop run streams to the Mac up to
 * the instant of a crash (the Mac: nc -l port > file). A failed connect or send turns it off. */
static bool stream_connect(void);

/* after a send failed (the Switch docked or undocked: a new address): a connect every 3 s from a
 * thread of its own, never on the thread logging */
static void *stream_retry(void *arg)
{
    (void)arg;
    for (int i = 0; i < 400 && g_sock < 0; i++) {
        sleep(3);
        if (stream_connect()) {
            break;
        }
    }
    g_stream_retry_on = false;
    return NULL;
}

void hl_log_stream_open(void)
{
    stream_connect();
}

static bool stream_connect(void)
{
    const char *a = getenv("SW2XBOX_LOGSTREAM");
    if (!a || g_sock >= 0) {
        return false;
    }
    char ip[64];
    snprintf(ip, sizeof(ip), "%s", a);
    char *colon = strchr(ip, ':');
    if (!colon) {
        return false;
    }
    *colon = 0;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)atoi(colon + 1));
    if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) {
        return false;
    }
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return false;
    }
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return false;
    }
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    const struct timeval tv = {0, 200000};   /* a dead link: a send gives up, the game runs on */
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    pthread_mutex_lock(&g_mu);
    g_sock = fd;
    pthread_mutex_unlock(&g_mu);
    return true;
}

static void stream_line(const char *line, int n)
{
    if (g_sock < 0 || n <= 0) {
        return;
    }
    for (int o = 0; o < n;) {
        const ssize_t w = send(g_sock, line + o, (size_t)(n - o), 0);
        if (w <= 0) {
            close(g_sock);
            g_sock = -1;
            if (!g_stream_retry_on) {   /* SW2XBOX: reconnect from a thread (a dock/undock) */
                g_stream_retry_on = true;
                pthread_t t;
                if (pthread_create(&t, NULL, stream_retry, NULL) == 0) {
                    pthread_detach(t);
                } else {
                    g_stream_retry_on = false;
                }
            }
            return;
        }
        o += (int)w;
    }
}

void hl_log_line(const char *tag, const char *msg)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    const double s = (double)(t.tv_sec - g_t0.tv_sec) + (t.tv_nsec - g_t0.tv_nsec) * 1e-9;
    pthread_mutex_lock(&g_mu);
#ifdef SW2XBOX_VIDEO
    /* bring-up: every line on the card before the next; with the trace on and nxlink
     * there, the lines go out over its socket at once and the card is only flushed */
    extern volatile int g_sw2_trace;
    (void)g_sw2_trace;
    const bool through = !g_stdout;    /* r61: with nxlink, its socket gets every line at once */
    const bool pause = !g_running;
#else
    const bool through = !g_running;
    const bool pause = through;
#endif
    if (g_file && g_won && g_running) {
        const int n = snprintf(g_wbuf[g_wcur] + g_wlen, WBUF - g_wlen, "[%9.3f] %s: %s\n", s, tag, msg);
        if (n > 0 && (size_t)n < WBUF - g_wlen) {
            g_wlen += (size_t)n;
        } else if (!g_wdropped && WBUF - g_wlen > 32) {
            g_wdropped = true;          /* the writer is behind: lines lost (noted once) */
            g_wlen += (size_t)snprintf(g_wbuf[g_wcur] + g_wlen, 32, "[log: lines dropped]\n");
        }
    } else if (g_file) {
        fprintf(g_file, "[%9.3f] %s: %s\n", s, tag, msg);
    }
    if (g_stdout) {
        printf("[%9.3f] %s: %s\n", s, tag, msg);
    }
    if (g_sock >= 0) {
        char line[1200];
        stream_line(line, snprintf(line, sizeof(line), "[%9.3f] %s: %s\n", s, tag, msg));
    }
#ifdef SW2XBOX_VIDEO
    if (g_stdout && !through) {
        fflush(stdout);
    }
#endif
    if (through || ++g_pending >= 100) {
        if (g_file && !g_won) {
            fflush(g_file);
            if (through && !g_sync && getenv("SW2XBOX_FSYNCLOG")) {   /* fflush reaches the FS service: kept across a crash */
                fsync(fileno(g_file));
            }
        }
        if (g_stdout) {
            fflush(stdout);
        }
        g_pending = 0;
    }
    pthread_mutex_unlock(&g_mu);
    if (pause && getenv("SW2XBOX_SLOWLOG")) {   /* r1x bring-up: 40 ms a line before the guest ran (13 s of the 14 s precompile) */
        svcSleepThread(40000000ll);
    }
}

void nc_log(const char *tag, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    hl_log_line(tag, buf);
}

void nc_dump_line(int fd, const char *line, size_t len)
{
    if (fd >= 0) {
        write(fd, line, len);
        return;
    }
    char tag[64] = "hakuX-native";
    const char *colon = memchr(line, ':', len);
    if (colon && (size_t)(colon - line) < sizeof(tag)) {
        memcpy(tag, line, (size_t)(colon - line));
        tag[colon - line] = '\0';
        len -= (size_t)(colon - line) + 1;
        line = colon + 1;
    }
    while (len && *line == ' ') {
        line++;
        len--;
    }
    while (len && line[len - 1] == '\n') {
        len--;
    }
    nc_log(tag, "%.*s", (int)len, line);
}
