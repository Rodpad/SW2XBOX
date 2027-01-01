/*
 * SW2XBOX headless: what the core links to from the parts this build leaves out
 * (HAKUX_HEADLESS): the HLE GPU (hw/xbox/hle, native/hle), savestates (native/state)
 * and the network (native/net). Each stub that the guest can reach logs once.
 */
#include <switch.h>

#include "native/core/core.h"
#include "native/hle/hle_native.h"
#include "native/net/net.h"
#include "native/state/state.h"

#include <dirent.h>
#include <errno.h>
#include <ftw.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ONCE(...)                                  \
    do {                                           \
        static bool said_;                         \
        if (!said_) {                              \
            said_ = true;                          \
            nc_log("sw2xbox-headless", __VA_ARGS__); \
        }                                          \
    } while (0)

/* ---------------------------------------------------------------- the HLE */

#ifndef SW2XBOX_VIDEO  /* the video build has the HLE GPU (native/hle, hw/xbox/hle) */

static char g_fatal[512];
static int g_fatal_kind;

void nc_hle_set_fatal(int kind, const char *why)
{
    g_fatal_kind = kind;
    snprintf(g_fatal, sizeof(g_fatal), "%s", why ? why : "");
    nc_log("sw2xbox-headless", "fatal (%d): %s", kind, g_fatal);
}
const char *hl_fatal_text(void) { return g_fatal[0] ? g_fatal : "(no reason given)"; }
const char *nc_hle_fatal(void) { return g_fatal[0] ? g_fatal : NULL; }
int nc_hle_fatal_kind(void) { return g_fatal_kind; }

void nc_hle_boot(NcKernel *k, NcVm *vm, NcCpu *cpu, const NcCpuContext *boot)
{
    (void)k; (void)vm; (void)cpu; (void)boot;
    nc_log("sw2xbox-headless", "hle: headless build: no HLE GPU, D3D runs as the title has it");
}
void nc_hle_hook(NcKernel *k, NcFrame *f) { (void)k; nc_frame_bypass_hook(f); }
bool nc_hle_hook_query(void *opaque, uint32_t eip) { (void)opaque; (void)eip; return false; }
void nc_hle_after_sysop(NcKernel *k) { (void)k; }
unsigned nc_hle_dirty_top(uint32_t *pages, uint32_t *counts, unsigned max)
{
    (void)pages; (void)counts; (void)max;
    return 0;
}
bool nc_hle_pb_active(void) { return false; }

/* push-buffer mode is never on headless (nv2a.c only calls these with it on) */
void hle_pb_kick(void) { ONCE("nv2a: first PGRAPH kick (headless: not decoded)"); }
void hle_pb_put(void) { ONCE("nv2a: first DMA_PUT (headless: not decoded)"); }
void hle_pb_pushed(uint32_t put) { (void)put; }
void hle_pb_get(void) {}
void hle_pb_display_start(uint32_t pa) { ONCE("nv2a: first display start %08x (headless: not shown)", pa); }
void hle_pb_display_mode(uint32_t pitch, uint32_t xfmt, unsigned hz)
{
    ONCE("nv2a: display mode pitch %u format %x %u Hz (headless: not shown)", pitch, xfmt, hz);
}
void hle_pb_vblank(void) {}
void hle_pb_overlay_changed(bool show) { (void)show; }
void hle_pb_subroutine_written(uint32_t v) { (void)v; }
void hle_pb_gamma(const uint8_t rgb[3][256]) { (void)rgb; }
bool hle_pb_flip_waiting(void) { return false; }
void hle_pb_flipped(uint32_t start) { (void)start; ONCE("nv2a: first flip (headless: not shown)"); }
uint64_t hle_back_swap_count(void) { return 0; }
void hle_hitch_pause(void) {}
void hle_host_mem_set_dirty(uint32_t pa, uint32_t len) { (void)pa; (void)len; }

#endif /* SW2XBOX_VIDEO */

/* -------------------------------------------------------------- savestates */

void nc_state_attach(struct NcCore *c) { (void)c; }
void nc_state_cpu_work(struct NcKernel *k, const struct NcFrame *f, bool idle) { (void)k; (void)f; (void)idle; }
const char *nc_state_load(const char *path) { (void)path; return "savestates are not in the headless build"; }
bool nc_state_read_info(const char *path, NcStateInfo *info) { (void)path; (void)info; return false; }

/* ------------------------------------------------------------- the network */

void nc_net_start(void) { nc_log("sw2xbox-headless", "net: headless build: the NIC has no network (link down)"); }
NcNetMode nc_net_mode(void) { return NC_NET_OFF; }
bool nc_net_link(void) { return false; }
void nc_net_set_mac(const uint8_t mac[6]) { (void)mac; }
void nc_net_send(const uint8_t *frame, size_t len) { (void)frame; (void)len; ONCE("net: first frame sent (dropped)"); }
size_t nc_net_recv(uint8_t *buf, size_t cap) { (void)buf; (void)cap; return 0; }
size_t nc_net_peek(void) { return 0; }
void nc_net_wait_rx(uint64_t timeout_ns)
{
    if (timeout_ns) {
        usleep((useconds_t)((timeout_ns > 100000000ull ? 100000000ull : timeout_ns) / 1000)); /* a wait the thread stop sees */
    }
}

/* ----------------------------------------------------------------- newlib */

/* pread/pwrite: libnx has none. Positioned I/O on a shared descriptor: the
 * position is saved and put back, under one lock for all descriptors. */
static pthread_mutex_t g_io = PTHREAD_MUTEX_INITIALIZER;

ssize_t pread(int fd, void *buf, size_t n, off_t off)
{
    pthread_mutex_lock(&g_io);
    const off_t was = lseek(fd, 0, SEEK_CUR);
    ssize_t r = -1;
    if (lseek(fd, off, SEEK_SET) == off) {
        size_t done = 0;
        while (done < n) {
            const ssize_t k = read(fd, (char *)buf + done, n - done);
            if (k <= 0) {
                break;
            }
            done += (size_t)k;
        }
        r = (ssize_t)done;
    }
    if (was >= 0) {
        lseek(fd, was, SEEK_SET);
    }
    pthread_mutex_unlock(&g_io);
    return r;
}

ssize_t pwrite(int fd, const void *buf, size_t n, off_t off)
{
    pthread_mutex_lock(&g_io);
    const off_t was = lseek(fd, 0, SEEK_CUR);
    ssize_t r = -1;
    if (lseek(fd, off, SEEK_SET) == off) {
        r = write(fd, buf, n);
    }
    if (was >= 0) {
        lseek(fd, was, SEEK_SET);
    }
    pthread_mutex_unlock(&g_io);
    return r;
}

long sysconf(int name)
{
    switch (name) {
    case _SC_NPROCESSORS_ONLN:
    case _SC_NPROCESSORS_CONF:
        return 3;
    case _SC_PAGESIZE:
        return 4096;
    default:
        errno = EINVAL;
        return -1;
    }
}

/* File times: the SD card's are what they are. */
int futimens(int fd, const struct timespec times[2]) { (void)fd; (void)times; return 0; }
int utimensat(int dirfd, const char *path, const struct timespec times[2], int flags)
{
    (void)dirfd; (void)path; (void)times; (void)flags;
    return 0;
}

/* nftw: a plain depth-first walk (io.c sums a partition's usage with it). */
static int walk(const char *dir, int (*fn)(const char *, const struct stat *, int, struct FTW *), int level)
{
    DIR *d = opendir(dir);
    if (!d) {
        return 0;
    }
    struct dirent *e;
    int r = 0;
    while (!r && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) {
            continue;
        }
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0) {
            continue;
        }
        struct FTW ftw = {.base = (int)(strlen(p) - strlen(e->d_name)), .level = level};
        if (S_ISDIR(st.st_mode)) {
            r = fn(p, &st, FTW_D, &ftw);
            if (!r && level < 32) {
                r = walk(p, fn, level + 1);
            }
        } else {
            r = fn(p, &st, FTW_F, &ftw);
        }
    }
    closedir(d);
    return r;
}

int nftw(const char *dir, int (*fn)(const char *, const struct stat *, int, struct FTW *), int fds, int flags)
{
    (void)fds; (void)flags;
    return walk(dir, fn, 1);
}

struct _reent;
int _getentropy_r(struct _reent *r, void *buf, size_t n)
{
    (void)r;
    randomGet(buf, n);
    return 0;
}
