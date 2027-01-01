/*
 * SW2XBOX headless: hakuX's native core on Switch 2 with no renderer, audio output or
 * input. Boots the first Xbox disc image in sdmc:/roms/xbox and runs it until it stops
 * (60 s, a guest HLT, an access the core can't do, an unimplemented kernel export, or
 * + pressed), logging the kernel calls it makes. Then it waits as a test agent for the
 * next build (sdmc:/switch/sw2xbox/agent, tools/remote_run.sh), or exits to hbmenu.
 *
 * Log: nxlink's stdout (when started by nxlink -s) and sdmc:/switch/sw2xbox/headless.log.
 */
#include <switch.h>
#include <switch2/memory/heap.h>

#include "native/core/core.h"
#include "native/core/irq.h"
#include "native/dev/usb.h"
#include "native/cpu/cpu.h"
#include "native/kernel/kernel.h"
#include "log.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define APP_DIR   "sdmc:/switch/sw2xbox"
#define AGENT_DIR APP_DIR "/agent"
#define ROM_DIR   "sdmc:/roms/xbox"
#ifdef SW2XBOX_VIDEO
#define VERSION   "video " APP_VERSION   /* (video/Makefile) */
#define LOG_NAME  "video.log"
#else
#define VERSION   "headless 0.1.2"
#define LOG_NAME  "headless.log"
#endif

#define L(...) nc_log("sw2xbox", __VA_ARGS__)

static NcCore g_core;
static volatile bool g_cpu_done;

/* ------------------------------------------------------------ the request */

typedef struct Request {
    char id[64];
    char nro[128];
    char action[32];
    unsigned seconds;
    unsigned idle; /* stop this many s after the last kernel call (0: off) */
    char smc[16]; /* "watch" (default: watched code pages), "full" (per instruction) or "none": FEX's code-change checks */
    unsigned dump;  /* video: seconds in to write guest RAM to ram.bin (0: none) */
    unsigned osd;   /* video: the stats overlay on at the start (default 1) */
    unsigned menu;  /* 1: + and - during the run go back to hbmenu, not to the agent loop (hand play) */
    char env[512];  /* "A=1;B=2": set before the core starts (bisects) */
    char stage[16]; /* video: "present" (display test only), "gpu", "render" or "" (all) */
} Request;

static void json_str(const char *j, const char *key, char *out, size_t len)
{
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    out[0] = 0;
    const char *p = strstr(j, pat);
    if (!p || !(p = strchr(p + strlen(pat), ':')) || !(p = strchr(p, '"'))) {
        return;
    }
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < len) {
        out[n++] = *p++;
    }
    out[n] = 0;
}

static unsigned json_uint(const char *j, const char *key, unsigned def)
{
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(j, pat);
    if (!p || !(p = strchr(p + strlen(pat), ':'))) {
        return def;
    }
    return (unsigned)strtoul(p + 1, NULL, 10);
}

static bool read_request(Request *r)
{
    memset(r, 0, sizeof(*r));
    FILE *f = fopen(AGENT_DIR "/request.json", "rb");
    if (!f) {
        return false;
    }
    char j[2048] = {0};
    fread(j, 1, sizeof(j) - 1, f);
    fclose(f);
    json_str(j, "id", r->id, sizeof(r->id));
    json_str(j, "nro", r->nro, sizeof(r->nro));
    json_str(j, "action", r->action, sizeof(r->action));
    r->seconds = json_uint(j, "seconds", 60);
    r->dump = json_uint(j, "dump", 0);
    r->idle = json_uint(j, "idle", 0);
    r->osd = json_uint(j, "osd", 2);
    r->menu = json_uint(j, "menu", 0);
    json_str(j, "smc", r->smc, sizeof(r->smc));
    json_str(j, "stage", r->stage, sizeof(r->stage));
    json_str(j, "env", r->env, sizeof(r->env));
    return r->id[0] != 0;
}

static void write_text(const char *path, const char *text)
{
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    /* tried a few times: FTP reading the file at that moment keeps it from being replaced
     * (b1's "finished" was never written) */
    for (int i = 0; i < 50; i++) {   /* r185: 10 s, was 2 s (hy2, 1 Jan: finished.tmp left, the batch waited on it) */
        FILE *f = fopen(tmp, "wb");
        if (f) {
            fputs(text, f);
            fclose(f);
            remove(path);
            if (rename(tmp, path) == 0) {
                return;
            }
        }
        svcSleepThread(200000000ll);
    }
}

/* ------------------------------------------------------- kernel call log */

#define RING 200
#define INDIVIDUAL 2000

static struct {
    uint16_t ordinal;
    uint32_t caller, result, thread;
    uint32_t args[4];
    uint64_t n;
} g_ring[RING];
static uint64_t g_kcalls;
static int g_threads_left; /* device threads left running after the run */
static uint64_t g_count[NC_KORDINAL_MAX], g_count_shown[NC_KORDINAL_MAX];

#ifdef SW2XBOX_VIDEO
/* r63: on entry too, after a VOICE_OFF (a call that faults never returns to kcall_observer) */
extern void (*nc_kcall_pre_observer)(unsigned, const char *, uint32_t, const uint32_t *, unsigned, uint32_t);
static void kcall_pre(unsigned ordinal, const char *name, uint32_t caller, const uint32_t *args, unsigned nargs,
                      uint32_t thread)
{
    (void)ordinal;
    extern volatile int g_sw2_apu_log;
    static unsigned after;
    static int seen;
    if (g_sw2_apu_log != seen) {
        seen = g_sw2_apu_log, after = 0;
    }
    if (g_sw2_apu_log && after++ < 1500) {
        nc_log("kcall>", "t%u %s(%08x %08x %08x %08x) from %08x", thread, name, nargs > 0 ? args[0] : 0,
               nargs > 1 ? args[1] : 0, nargs > 2 ? args[2] : 0, nargs > 3 ? args[3] : 0, caller);
    }
}
#endif
static void kcall_observer(unsigned ordinal, const char *name, uint32_t caller, const uint32_t *args, unsigned nargs,
                           uint32_t result, uint32_t thread)
{
    const uint64_t n = g_kcalls++;
    if (ordinal < NC_KORDINAL_MAX) {
        g_count[ordinal]++;
    }
    const unsigned slot = (unsigned)(n % RING);
    g_ring[slot].ordinal = (uint16_t)ordinal;
    g_ring[slot].caller = caller;
    g_ring[slot].result = result;
    g_ring[slot].thread = thread;
    g_ring[slot].n = n;
    for (unsigned i = 0; i < 4; i++) {
        g_ring[slot].args[i] = i < nargs ? args[i] : 0;
    }
#ifdef SW2XBOX_VIDEO
    extern volatile int g_sw2_trace;
    const bool hot = name && (!strcmp(name, "KeQueryPerformanceCounter") || !strcmp(name, "NtWaitForSingleObjectEx") ||
                              !strcmp(name, "NtReleaseMutant"));
    extern volatile int g_sw2_apu_log;
    static unsigned after_off;
    static int off_seen;
    if (g_sw2_apu_log != off_seen) {
        off_seen = g_sw2_apu_log;
        after_off = 0;
    }
    if (n < INDIVIDUAL || (g_sw2_trace && !hot) || (g_sw2_apu_log && after_off++ < 1500)) {
#else
    if (n < INDIVIDUAL) {
#endif
        char a[64] = "";
        size_t o = 0;
        for (unsigned i = 0; i < nargs && i < 4; i++) {
            o += (size_t)snprintf(a + o, sizeof(a) - o, "%s%08x", i ? " " : "", args[i]);
        }
        nc_log("kcall", "#%llu t%u %s(%s)%s = %08x from %08x (n=%llu)", (unsigned long long)n + 1, thread, name, a,
               nargs > 4 ? " ..." : "", result, caller, (unsigned long long)g_count[ordinal]);
    }
}

/* SW2XBOX_BLOCKPROF=1: the JIT's block counts (FEX JIT.cpp), every 30 s and at the stop; a plain table read */
extern void sw2_blockprof_dump(void (*log)(const char *), const char *when, void (*code)(uint32_t eip, char *out, size_t size));
static void blockprof_line(const char *l) { nc_log("blockprof", "%s", l); }
/* 48 guest bytes at a block's address, in hex (nc_vm_rd: zeros for an unmapped page, no fault) */
static void blockprof_code(uint32_t eip, char *out, size_t size)
{
    uint8_t b[48];
    nc_vm_rd(&g_core.vm, eip, b, sizeof(b));
    size_t n = 0;
    for (size_t i = 0; i < sizeof(b) && n + 3 < size; i++) {
        n += (size_t)snprintf(out + n, size - n, "%02x", b[i]);
    }
}
static void blockprof_dump(const char *when)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SW2XBOX_BLOCKPROF");
        on = e && e[0] == '1';
    }
    if (on) {
        sw2_blockprof_dump(blockprof_line, when, blockprof_code);
    }
}

/* the exports called since the last summary, busiest first */
static void kcall_summary(const char *when)
{
    char line[900];
    size_t o = 0;
    unsigned shown = 0;
    bool used[NC_KORDINAL_MAX] = {false};
    for (unsigned r = 0; r < 12; r++) {
        unsigned best = 0;
        uint64_t best_n = 0;
        for (unsigned i = 1; i < NC_KORDINAL_MAX; i++) {
            const uint64_t d = g_count[i] - g_count_shown[i];
            if (!used[i] && d > best_n) {
                best = i, best_n = d;
            }
        }
        if (!best) {
            break;
        }
        used[best] = true;
        const NcKExport *e = nc_kernel_export(best);
        o += (size_t)snprintf(line + o, sizeof(line) - o, "%s%s x%llu", shown++ ? ", " : "", e ? e->name : "?",
                              (unsigned long long)best_n);
    }
    for (unsigned i = 0; i < NC_KORDINAL_MAX; i++) {
        g_count_shown[i] = g_count[i];
    }
    nc_log("kcall", "%s: %llu calls in all%s%s", when, (unsigned long long)g_kcalls, shown ? "; since last: " : "",
           shown ? line : "");
}

/* once a second, on the card before a crash: the last 6 kernel calls (and the swap count) */
static void kcall_ring_tail(const char *when)
{
    char line[600];
    size_t o = 0;
    const uint64_t total = __atomic_load_n(&g_kcalls, __ATOMIC_RELAXED);
    for (uint64_t n = total > 6 ? total - 6 : 0; n < total && o < sizeof(line) - 80; n++) {
        const unsigned sl = (unsigned)(n % RING);
        const NcKExport *e = nc_kernel_export(g_ring[sl].ordinal);
        o += (size_t)snprintf(line + o, sizeof(line) - o, "%s t%u %s(%08x)=%08x@%08x", o ? "," : "", g_ring[sl].thread,
                              e ? e->name : "?", g_ring[sl].args[0], g_ring[sl].result, g_ring[sl].caller);
    }
#ifdef SW2XBOX_VIDEO
    extern uint64_t hle_back_swap_count(void);
    const unsigned long long swaps = (unsigned long long)hle_back_swap_count();
#else
    const unsigned long long swaps = 0;
#endif
    nc_log("ring", "%s: swap %llu, last calls:%s", when, swaps, line);
}

static void kcall_dump_ring(void)
{
    const uint64_t total = g_kcalls;
    const uint64_t first = total > RING ? total - RING : 0;
    nc_log("kcall", "the last %llu kernel calls:", (unsigned long long)(total - first));
    for (uint64_t n = first; n < total; n++) {
        const unsigned s = (unsigned)(n % RING);
        const NcKExport *e = nc_kernel_export(g_ring[s].ordinal);
        nc_log("kcall", "  #%llu t%u %s(%08x %08x %08x %08x) = %08x from %08x", (unsigned long long)n + 1,
               g_ring[s].thread, e ? e->name : "?", g_ring[s].args[0], g_ring[s].args[1], g_ring[s].args[2],
               g_ring[s].args[3], g_ring[s].result, g_ring[s].caller);
    }
    nc_log("kcall", "exports called (count):");
    char line[900];
    size_t o = 0;
    for (unsigned i = 1; i < NC_KORDINAL_MAX; i++) {
        if (!g_count[i]) {
            continue;
        }
        const NcKExport *e = nc_kernel_export(i);
        o += (size_t)snprintf(line + o, sizeof(line) - o, "%s %s=%llu", o ? "," : "", e ? e->name : "?",
                              (unsigned long long)g_count[i]);
        if (o > 700) {
            nc_log("kcall", " %s", line);
            o = 0;
        }
    }
    if (o) {
        nc_log("kcall", " %s", line);
    }
}

/* --------------------------------------------------------------- the image */

static bool is_image(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot && (!strcasecmp(dot, ".iso") || !strcasecmp(dot, ".xiso")) && name[0] != '.';
}

static int cmp_str(const void *a, const void *b)
{
    return strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

/* whether name contains part, case aside */
static bool name_has(const char *name, const char *part)
{
    const size_t m = strlen(part);
    for (const char *p = name; *p; p++) {
        if (!strncasecmp(p, part, m)) {
            return true;
        }
    }
    return !m;
}

/* Started from the homebrew menu (not by the agent loop, which starts its builds from AGENT_DIR):
 * agent/request.json isn't read, the game runs until + and - or the system ends it, and with
 * more than one image a chooser comes first. */
static bool g_play;
static PadState *g_play_pad;

/* The chooser (play, more than one image): the d-pad picks, A starts, + and - together go back to
 * the homebrew menu. The last game played comes up first (APP_DIR/last_image.txt). The headless
 * build has no screen: it takes the first image. */
#ifdef SW2XBOX_VIDEO
static unsigned choose_image(char *const *names, unsigned n)
{
    extern void sw2_video_list_screen(const char *title, const char *const *items, int n, int sel, const char *foot);
    extern void sw2_video_wait_screen_off(void);
    unsigned sel = 0;
    char last[256] = "";
    FILE *f = fopen(APP_DIR "/last_image.txt", "r");
    if (f) {
        if (fgets(last, sizeof(last), f)) {
            last[strcspn(last, "\r\n")] = 0;
        }
        fclose(f);
    }
    for (unsigned i = 0; i < n; i++) {
        if (!strcmp(names[i], last)) {
            sel = i;
        }
    }
    PadState *pad = g_play_pad;
    bool redraw = true;
    const uint64_t t0 = armGetSystemTick();
    for (;;) {
        if (!g_play && armTicksToNs(armGetSystemTick() - t0) > 3000000000ull) {   /* a test: the shown pick after 3 s */
            L("chooser (test): %s", names[sel]);
            sw2_video_wait_screen_off();
            return sel;
        }
        if (!appletMainLoop()) {
            sw2_video_wait_screen_off();
            return UINT32_MAX;
        }
        if (redraw) {
            sw2_video_list_screen("SW2XBOX: choose a game", (const char *const *)names, (int)n, (int)sel,
                                  "D-pad: choose   A: start   + and -: back to the homebrew menu");
            redraw = false;
        }
        padUpdate(pad);
        const u64 down = padGetButtonsDown(pad), held = padGetButtons(pad);
        if ((held & (HidNpadButton_Plus | HidNpadButton_Minus)) == (HidNpadButton_Plus | HidNpadButton_Minus)) {
            L("chooser: back to the homebrew menu");
            sw2_video_wait_screen_off();
            return UINT32_MAX;
        }
        if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
            sel = (sel + 1) % n, redraw = true;
        }
        if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
            sel = (sel + n - 1) % n, redraw = true;
        }
        if (down & HidNpadButton_A) {
            L("chooser: %s", names[sel]);
            sw2_video_wait_screen_off();
            return sel;
        }
        svcSleepThread(16000000ll);
    }
}
#endif

/* The image to run, in path (SW2XBOX_IMAGE, the chooser, or the first by name); false if none. */
static char g_relaunch_image[512];   /* r191: a relaunch's image (APP_DIR/relaunch-image.txt), booted without a choice */
static bool find_image(char *path, size_t len)
{
    if (g_relaunch_image[0]) {
        snprintf(path, len, "%s", g_relaunch_image);
        return true;
    }
    DIR *d = opendir(ROM_DIR);
    if (!d) {
        L("no %s folder (%s)", ROM_DIR, strerror(errno));
        return false;
    }
    char *names[64];
    unsigned n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 64) {
        if (is_image(e->d_name)) {
            names[n++] = strdup(e->d_name);
        }
    }
    closedir(d);
    if (!n) {
        L("no .iso/.xiso in %s", ROM_DIR);
        return false;
    }
    qsort(names, n, sizeof(names[0]), cmp_str);
    for (unsigned i = 0; i < n; i++) {
        L("image %u: %s", i, names[i]);
    }
    unsigned pick = 0;
    const char *want = getenv("SW2XBOX_IMAGE");   /* a request's: the image whose name contains it */
    if (want && *want && !getenv("SW2XBOX_CHOOSER")) {
        unsigned i = 0;
        while (i < n && !name_has(names[i], want)) {
            i++;
        }
        if (i == n) {
            L("no image named like '%s' in %s", want, ROM_DIR);
            for (unsigned k = 0; k < n; k++) {
                free(names[k]);
            }
            return false;
        }
        pick = i;
#ifdef SW2XBOX_VIDEO
    } else if ((g_play && n > 1) || getenv("SW2XBOX_CHOOSER")) {   /* (SW2XBOX_CHOOSER: a test, any count) */
        pick = choose_image(names, n);
        if (pick == UINT32_MAX) {
            for (unsigned k = 0; k < n; k++) {
                free(names[k]);
            }
            return false;
        }
#endif
    }
    snprintf(path, len, "%s/%s", ROM_DIR, names[pick]);
    if (g_play) {
        write_text(APP_DIR "/last_image.txt", names[pick]);
    }
    for (unsigned i = 0; i < n; i++) {
        free(names[i]);
    }
    return true;
}

static void log_title(NcCore *c)
{
    const HleXbeInfo *x = &c->xbe.info;
    const uint32_t cert = nc_vm_rd32(&c->vm, x->base + 0x118);
    char name[41] = {0};
    for (unsigned i = 0; i < 40; i++) {
        const uint16_t ch = (uint16_t)(nc_vm_rd32(&c->vm, cert + 0xC + 2 * i) & 0xffff);
        if (!ch) {
            break;
        }
        name[i] = ch < 0x80 && isprint(ch) ? (char)ch : '?';
    }
    L("title \"%s\", cert title id %08x, entry %08x, base %08x, image %u bytes, %s keys", name,
      nc_vm_rd32(&c->vm, cert + 8), x->entry, x->base, x->sizeof_image, x->debug_keys ? "debug" : "retail");
    for (unsigned i = 0; i < x->nsections; i++) {
        const HleXbeSection *s = &x->sections[i];
        L("  section %-8s va %08x size %08x raw %08x+%x flags %08x", s->name, s->va, s->vsize, s->raw_off,
          s->raw_size, s->flags);
    }
    for (unsigned i = 0; i < x->nlibs; i++) {
        L("  library %s", x->libs[i].name);
    }
    /* the resolved thunk table: names */
    char line[800];
    size_t o = 0;
    unsigned n = 0;
    for (uint32_t t = x->kernel_thunk; n < 400; t += 4) {
        const uint32_t target = nc_vm_rd32(&c->vm, t);
        if (!target) {
            break;
        }
        const char *nm = "?";
        for (unsigned ord = 1; ord < NC_KORDINAL_MAX; ord++) {
            if (nc_kernel_resolve(&c->kernel, ord) == target) {
                const NcKExport *e = nc_kernel_export(ord);
                nm = e ? e->name : "?";
                break;
            }
        }
        o += (size_t)snprintf(line + o, sizeof(line) - o, "%s%s", o ? " " : "", nm);
        n++;
        if (o > 600) {
            L("  imports: %s", line);
            o = 0;
        }
    }
    if (o) {
        L("  imports: %s", line);
    }
    L("%u kernel imports resolved", c->xbe.thunks);
}

/* ------------------------------------------------------------------ the run */

static void cpu_thread(void *arg)
{
    NcCore *c = arg;
    extern void sw2_thread_name_self(const char *);
    sw2_thread_name_self("guest");
    nc_core_run(c);
    g_cpu_done = true;
}

static void stop_guest(NcCore *c, const char *why)
{
    if (!c->kernel.stop) {
        nc_kernel_request_stop(&c->kernel, NULL, "%s", why);
    }
    nc_cpu_request_interrupt(c->cpu);
}

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static void make_dirs(void)
{
    mkdir("sdmc:/switch", 0777);
    mkdir(APP_DIR, 0777);
    mkdir(AGENT_DIR, 0777);
    mkdir(APP_DIR "/hdd", 0777);
    for (int p = 1; p <= 5; p++) {
        char d[96];
        snprintf(d, sizeof(d), APP_DIR "/hdd/Partition%d", p);
        mkdir(d, 0777);
    }
}

extern const char *hl_fatal_text(void);
extern bool hl_selftest(void);

/* The front end (ui/, the video build): the game list, settings and the in-game menu. Without it (the
 * headless build, it could not start, or SW2XBOX_NOFRONT): the chooser above and video.c's menu. */
#ifdef SW2XBOX_VIDEO
#include "front.h"
extern bool sw2_video_front_open(const char *self);
extern void sw2_video_front_loading(void);
#else
static bool sw2_front_on(void) { return false; }
#endif
static bool g_again;    /* the front end wants this NRO started again (its list, or the game's reset) */

/* Boots and runs the first image; the stop's reason in why. */
#ifdef SW2XBOX_VIDEO
extern void sw2_video_init(const char *base);
extern void sw2_video_frame(void);
extern void sw2_video_exit(void);
extern void sw2_video_osd_set(bool on);
extern bool sw2_video_osd_toggle(void);
uint64_t sw2_kcalls(void)
{
    return __atomic_load_n(&g_kcalls, __ATOMIC_RELAXED);
}
#endif

/* The Switch controller as the Xbox gamepad of player 1 (USB, dev/xid.c), by position:
 * B/A/Y/X as the Xbox's A/B/X/Y, + Start, - Back, L white, R black, ZL/ZR the
 * triggers, the sticks and their clicks. + and - together end the run. */
/* Test runs without a player: SW2XBOX_PRESS="30-120/3:A,45:START" presses the Xbox's A every
 * 3 s from 30 to 120 s after the guest starts, and Start at 45 s (each held 150 ms). Buttons:
 * A B X Y START BACK UP DOWN LEFT RIGHT. Sticks: "50-110:LX=-100,50-110:RX=40" holds them.
 * "88:RIGHTx5": five separate taps from 88 s (a menu moved exactly five steps). */
/* SW2XBOX_NODIM: the media playback state on while the title runs; the front end's menu calls
 * sw2_nodim_pause(true) while it holds the title paused and (false) when it lets it go on, so a
 * paused game dims and sleeps as usual */
static bool g_nodim, g_nodim_set;
void sw2_nodim_pause(bool paused)
{
    const bool want = g_nodim && !paused;
    if (want != g_nodim_set) {
        g_nodim_set = want;
        L("no dim: media playback state %s: rc %x", want ? "on" : "off", appletSetMediaPlaybackState(want));
    }
}

extern volatile uint64_t g_sw2_level_vbl;
static void press_named(NcPadState *s, const char *btn)
{
    if (!strcmp(btn, "A")) s->analog[0] = 0xff;
    else if (!strcmp(btn, "B")) s->analog[1] = 0xff;
    else if (!strcmp(btn, "X")) s->analog[2] = 0xff;
    else if (!strcmp(btn, "Y")) s->analog[3] = 0xff;
    else if (!strcmp(btn, "START")) s->buttons |= NC_PAD_START;
    else if (!strcmp(btn, "BACK")) s->buttons |= NC_PAD_BACK;
    else if (!strcmp(btn, "UP")) s->buttons |= NC_PAD_DPAD_UP;
    else if (!strcmp(btn, "DOWN")) s->buttons |= NC_PAD_DPAD_DOWN;
    else if (!strcmp(btn, "LEFT")) s->buttons |= NC_PAD_DPAD_LEFT;
    else if (!strcmp(btn, "RIGHT")) s->buttons |= NC_PAD_DPAD_RIGHT;
}

static void script_presses(NcPadState *s)
{
    static const char *spec;
    static bool read;
    static uint64_t t0;
    if (!read) {
        read = true;
        spec = getenv("SW2XBOX_PRESS");
        t0 = now_ms();
        if (spec) {
            L("scripted presses: %s", spec);
        }
    }
    if (!spec) {
        return;
    }
    if (g_sw2_level_vbl && getenv("SW2XBOX_REPLAY")) {
        static bool said;
        if (!said) {
            said = true;
            L("scripted presses: stopped (a level loaded: the replay's turn)");
        }
        return;
    }
    const uint64_t t = now_ms() - t0;
    for (const char *p = spec; *p;) {
        /* times in seconds, tenths allowed ("88.0-88.4:LX=100": a stick held 0.4 s) */
        double fa = 0, fb = 0, fper = 0;
        char btn[8] = "";
        int used = 0, pct = 0, taps = 0;
        if (sscanf(p, "%lf-%lf:%2[LRXY]=%d%n", &fa, &fb, btn, &pct, &used) == 4) {
            /* a stick held from a to b s: LX LY RX RY = -100..100 (percent) */
            if (t >= (uint64_t)(fa * 1000) && t <= (uint64_t)(fb * 1000)) {
                const int v = pct * 32767 / 100;
                if (!strcmp(btn, "LX")) s->lx = (int16_t)v;
                else if (!strcmp(btn, "LY")) s->ly = (int16_t)v;
                else if (!strcmp(btn, "RX")) s->rx = (int16_t)v;
                else if (!strcmp(btn, "RY")) s->ry = (int16_t)v;
            }
            p += used;
        } else if (sscanf(p, "%lf:%7[A-Z]x%d%n", &fa, btn, &taps, &used) == 3 && taps > 0) {
            /* "a:RIGHTx5": 5 taps from a s, each 150 ms down and 350 ms up: one menu step each,
             * where a held button auto-repeats a varying number of steps */
            const uint64_t a = (uint64_t)(fa * 1000);
            if (t >= a && t < a + (uint64_t)taps * 500 && (t - a) % 500 < 150) {
                press_named(s, btn);
            }
            p += used;
        } else if (sscanf(p, "%lf-%lf/%lf:%7[A-Z]%n", &fa, &fb, &fper, btn, &used) == 4 ||
            (fper = -1, sscanf(p, "%lf-%lf:%7[A-Z]%n", &fa, &fb, btn, &used) == 3) ||
            (fper = 0, fb = 0, sscanf(p, "%lf:%7[A-Z]%n", &fa, btn, &used) == 2)) {
            /* "a:B" a 150 ms press; "a-b/p:B" one every p s; "a-b:B" held from a to b */
            const uint64_t a = (uint64_t)(fa * 1000), per = fper > 0 ? (uint64_t)(fper * 1000) : 0;
            const uint64_t b = fb > 0 ? (uint64_t)(fb * 1000) : a;
            bool on = false;
            if (fper < 0) {
                on = t >= a && t <= b;
            } else if (t >= a && t <= b + 150) {
                const uint64_t in = per ? (t - a) % per : t - a;
                on = in < 150;
            }
            if (on) {
                press_named(s, btn);
            }
            p += used;
        } else {
            break;
        }
        if (*p == ',') {
            p++;
        } else {
            break;
        }
    }
}

/* Benchmark input, recorded and replayed (SW2XBOX_REPLAY=path). The clock is the emulated
 * vblank count since the saved game was opened (kernel/io.c sets g_sw2_save_vbl when a UDATA
 * savegame.bin is opened), latched when a recording or a replay starts: a replay lines up with
 * the recording whatever the frame rate or how long the load took. L + R + d-pad down starts
 * and stops a recording, saved to agent/input-rec.bin (the chord itself is not recorded). */
volatile uint64_t g_sw2_save_vbl;
volatile uint64_t g_sw2_level_vbl;   /* a level loaded (kernel/io.c: Halo's checkpoint written) */
extern uint64_t nc_dev_nv2a_vblanks(void);
#ifdef SW2XBOX_VIDEO
extern void sw2_video_note(const char *text, unsigned seconds);
#else
static void sw2_video_note(const char *text, unsigned seconds) { (void)text; (void)seconds; }
#endif
typedef struct RecEv {
    uint32_t vbl;
    NcPadState s;
} RecEv;
#define REC_MAX 32768
#define REC_FILE AGENT_DIR "/input-rec.bin"
static RecEv *g_rec;
static unsigned g_rec_n;
static bool g_rec_on;
static uint64_t g_rec_anchor;

static bool pad_same(const NcPadState *a, const NcPadState *b)
{
    return a->buttons == b->buttons && !memcmp(a->analog, b->analog, sizeof(a->analog)) && a->lx == b->lx &&
           a->ly == b->ly && a->rx == b->rx && a->ry == b->ry;
}

static uint32_t g_rec_win0, g_rec_win1;   /* the take: its first and last vblank (offsets from the save's opening) */

static void rec_save(void)
{
    FILE *f = fopen(REC_FILE ".tmp", "wb");
    if (!f) {
        L("record: can't write %s", REC_FILE);
        return;
    }
    fwrite("SW2REC2", 1, 8, f);
    fwrite(&g_rec_n, 4, 1, f);
    fwrite(&g_rec_win0, 4, 1, f);
    fwrite(&g_rec_win1, 4, 1, f);
    for (unsigned i = 0; i < g_rec_n; i++) {
        const RecEv *e = &g_rec[i];
        fwrite(&e->vbl, 4, 1, f);
        fwrite(&e->s.buttons, 2, 1, f);
        fwrite(e->s.analog, 1, 8, f);
        fwrite(&e->s.lx, 2, 1, f), fwrite(&e->s.ly, 2, 1, f), fwrite(&e->s.rx, 2, 1, f), fwrite(&e->s.ry, 2, 1, f);
    }
    fclose(f);
    remove(REC_FILE);
    rename(REC_FILE ".tmp", REC_FILE);
}

/* Every pad change from the saved game's opening is kept (a take that starts after another, or
 * after a walk, replays from the load with what came before it); the take (L + R + d-pad down,
 * twice) is the window the benchmark measures. The file holds all of it, up to the take's end. */
static void record_step(PadState *pad, const NcPadState *s)
{
    const u64 b = padGetButtons(pad);
    const u64 chord = HidNpadButton_L | HidNpadButton_R | HidNpadButton_Down;
    static bool was;
    const bool now = (b & chord) == chord;
    const uint64_t vbl = nc_dev_nv2a_vblanks();
    const uint64_t anchor = g_sw2_save_vbl;
    char msg[80];
    if (!anchor) {
        was = now;
        return;
    }
    if (!g_rec) {
        g_rec = malloc(REC_MAX * sizeof(RecEv));
        if (!g_rec) {
            return;
        }
    }
    if (anchor != g_rec_anchor) {   /* the save (again): everything from here */
        g_rec_anchor = anchor, g_rec_n = 0, g_rec_on = false;
    }
    const uint32_t off = (uint32_t)(vbl - anchor);
    if (now && !was) {
        if (!g_rec_on) {
            g_rec_on = true, g_rec_win0 = off;
            sw2_video_note("REC  (L + R + down stops)", 0);
            L("record: take started %.2f s after the save was opened", off / 120.0);
        } else {
            g_rec_on = false, g_rec_win1 = off;
            rec_save();
            snprintf(msg, sizeof(msg), "Recorded %.1f s: saved", (g_rec_win1 - g_rec_win0) / 120.0);
            sw2_video_note(msg, 6);
            L("record: take stopped: %.2f s to %.2f s after the save was opened, %u changes from the save in %s",
              g_rec_win0 / 120.0, g_rec_win1 / 120.0, g_rec_n, REC_FILE);
        }
    }
    was = now;
    NcPadState r = *s;
    if ((b & (HidNpadButton_L | HidNpadButton_R)) == (HidNpadButton_L | HidNpadButton_R)) {
        r.analog[4] = r.analog[5] = 0;      /* the chord's buttons aren't recorded */
        r.buttons &= (uint16_t)~NC_PAD_DPAD_DOWN;
    }
    if (g_rec_n && pad_same(&g_rec[g_rec_n - 1].s, &r)) {
        return;
    }
    if (g_rec_n == REC_MAX) {
        return;                     /* full: what's kept is from the save on (about 10 min of play) */
    }
    if (!g_rec_n && off > 0) {      /* the pad as it was at the save's opening */
        g_rec[0].vbl = 0, g_rec[0].s = (NcPadState){0};
        g_rec_n = 1;
    }
    g_rec[g_rec_n].vbl = off;
    g_rec[g_rec_n++].s = r;
}

/* The replay: the recorded pad, in place of the controller, from the recording's first change
 * (offset from the save's opening) to its last. */
static uint32_t g_replay_w0, g_replay_w1;
static bool g_replay_take_reset;
static void replay_step(NcPadState *s)
{
    static RecEv *ev;
    static unsigned n, at;
    static bool read, started, done;
    static uint64_t anchor;
    if (!read) {
        read = true;
        const char *path = getenv("SW2XBOX_REPLAY");
        FILE *f = path ? fopen(path, "rb") : NULL;
        char magic[8];
        unsigned cnt = 0;
        uint32_t w0 = 0, w1 = 0;
        const bool v2 = f && fread(magic, 1, 8, f) == 8 && !memcmp(magic, "SW2REC2", 8);
        if (f && (v2 || !memcmp(magic, "SW2REC1", 8)) && fread(&cnt, 4, 1, f) == 1 &&
            (!v2 || (fread(&w0, 4, 1, f) == 1 && fread(&w1, 4, 1, f) == 1)) &&
            cnt && cnt <= REC_MAX && (ev = malloc(cnt * sizeof(RecEv)))) {
            for (n = 0; n < cnt; n++) {
                RecEv *e = &ev[n];
                memset(e, 0, sizeof(*e));
                if (fread(&e->vbl, 4, 1, f) != 1 || fread(&e->s.buttons, 2, 1, f) != 1 || fread(e->s.analog, 1, 8, f) != 8 ||
                    fread(&e->s.lx, 2, 1, f) != 1 || fread(&e->s.ly, 2, 1, f) != 1 || fread(&e->s.rx, 2, 1, f) != 1 ||
                    fread(&e->s.ry, 2, 1, f) != 1) {
                    break;
                }
            }
            L("replay: %s: %u changes, %.2f s to %.2f s after the save is opened; the take %.2f s to %.2f s", path, n,
              ev[0].vbl / 120.0, n ? ev[n - 1].vbl / 120.0 : 0.0, w0 / 120.0, w1 / 120.0);
            g_replay_w0 = w0, g_replay_w1 = w1;
        } else if (path) {
            L("replay: %s can't be read", path);
        }
        if (f) {
            fclose(f);
        }
    }
    if (!n || done) {
        return;
    }
    const uint64_t vbl = nc_dev_nv2a_vblanks();
    if (!started && !g_sw2_level_vbl) {
        return;     /* the level's load (its checkpoint written) arms it: the menu opens the save too */
    }
    if (!started) {
        /* until the first input the save's opening may still move (Halo opens it three times
         * in a load): the anchor follows it until then, as the recording's did */
        static const NcPadState none;
        unsigned first = 0;
        while (first + 1 < n && pad_same(&ev[first].s, &none)) {
            first++;
        }
        if (!g_sw2_save_vbl || vbl - g_sw2_save_vbl < ev[first].vbl) {
            return;
        }
        started = true, anchor = g_sw2_save_vbl;
        L("replay: started");
    }
    /* Halo opens the save three times in a load (about 7 s apart at most): the recording's
     * clock is the last of them. An open within 15 s of the anchor moves it, and the replay
     * starts over from there. */
    if (g_sw2_save_vbl != anchor && g_sw2_save_vbl - anchor < 15 * 120) {   /* the same load */
        anchor = g_sw2_save_vbl, at = 0, g_replay_take_reset = true;
        L("replay: the save opened again: started over from it");
    }
    const uint64_t off = vbl - anchor;
    while (at + 1 < n && ev[at + 1].vbl <= off) {
        at++;
    }
    {   /* the take's window, marked in the log for the benchmark (tools/bench.py --replay) */
        static bool in_take, take_done;
        if (g_replay_take_reset) {
            g_replay_take_reset = false, in_take = take_done = false;
        }
        if (g_replay_w1 && !in_take && off >= g_replay_w0) {
            in_take = true;
            L("replay: take begins");
        }
        if (g_replay_w1 && in_take && !take_done && off >= g_replay_w1) {
            take_done = true;
            L("replay: take ends");
        }
    }
    if (at + 1 == n && off > ev[at].vbl + 1 && (!g_replay_w1 || off > g_replay_w1)) {
        done = true;
        L("replay: done");
        return;
    }
    *s = ev[at].s;
}

/* Player 1's pad to the guest, by way of the recorder, a replay and the scripted presses. */
static void pad_give(PadState *pad, NcPadState *s)
{
    if ((padGetButtons(pad) & (HidNpadButton_Plus | HidNpadButton_Minus)) == (HidNpadButton_Plus | HidNpadButton_Minus)) {
        s->buttons &= (uint16_t)~(NC_PAD_START | NC_PAD_BACK);  /* the exit chord */
    }
    record_step(pad, s);
    replay_step(s);
    script_presses(s);
    nc_pad_set(0, s);
}

static void pad_to_guest(PadState *pad)
{
    const u64 b = padGetButtons(pad);
    const HidAnalogStickState l = padGetStickPos(pad, 0), r = padGetStickPos(pad, 1);
    NcPadState s = {0};
    s.buttons = (b & HidNpadButton_Up ? NC_PAD_DPAD_UP : 0) | (b & HidNpadButton_Down ? NC_PAD_DPAD_DOWN : 0) |
                (b & HidNpadButton_Left ? NC_PAD_DPAD_LEFT : 0) | (b & HidNpadButton_Right ? NC_PAD_DPAD_RIGHT : 0) |
                (b & HidNpadButton_Plus ? NC_PAD_START : 0) | (b & HidNpadButton_Minus ? NC_PAD_BACK : 0) |
                (b & HidNpadButton_StickL ? NC_PAD_LTHUMB : 0) | (b & HidNpadButton_StickR ? NC_PAD_RTHUMB : 0);
    s.analog[0] = b & HidNpadButton_B ? 0xff : 0;   /* A */
    s.analog[1] = b & HidNpadButton_A ? 0xff : 0;   /* B */
    s.analog[2] = b & HidNpadButton_Y ? 0xff : 0;   /* X */
    s.analog[3] = b & HidNpadButton_X ? 0xff : 0;   /* Y */
    s.analog[4] = b & HidNpadButton_R ? 0xff : 0;   /* black */
    s.analog[5] = b & HidNpadButton_L ? 0xff : 0;   /* white */
    s.analog[6] = b & HidNpadButton_ZL ? 0xff : 0;  /* left trigger */
    s.analog[7] = b & HidNpadButton_ZR ? 0xff : 0;  /* right trigger */
    s.lx = (int16_t)l.x, s.ly = (int16_t)l.y, s.rx = (int16_t)r.x, s.ry = (int16_t)r.y;
    pad_give(pad, &s);
}

/* A run ended from the Mac: agent/stop appears (FTP), a thread looks once a second (not the
 * frame loop: a card stat can take milliseconds), the file is removed and the run ends as + and
 * - would end it. */
static volatile bool g_stop_file, g_stop_watch_on;
static Thread g_stop_th;
/* Breadcrumbs for a crash in a level load (the log has nothing after it): from the save's
 * opening for 20 s, every 100 ms, the guest's EIP, counters and the last kernel calls go to
 * the log (run from nxlink, its socket gets each line as it is written). */
extern volatile uint64_t g_sw2_save_vbl;
extern uint64_t nc_dev_nv2a_vblanks(void);
static void crumb_write(uint64_t vbl)
{
    extern uint32_t sw2_cpu_frame_rip(void);
    extern uint64_t g_code_hits, g_code_hits_deferred, g_sw2_jit_blocks, g_slow_dev, g_slow_straddle, g_slow_watch;
    char buf[1024];
    int n = snprintf(buf, sizeof(buf), "vbl +%llu eip %08x kcalls %llu jit %llu codehits %llu/%llu slow %llu/%llu/%llu |",
                     (unsigned long long)(vbl - g_sw2_save_vbl), sw2_cpu_frame_rip(),
                     (unsigned long long)g_kcalls, (unsigned long long)g_sw2_jit_blocks, (unsigned long long)g_code_hits,
                     (unsigned long long)g_code_hits_deferred, (unsigned long long)g_slow_dev,
                     (unsigned long long)g_slow_straddle, (unsigned long long)g_slow_watch);
    const uint64_t k = g_kcalls;
    for (unsigned i = 1; i <= 6 && i <= k && n < (int)sizeof(buf) - 48; i++) {
        const unsigned slot = (unsigned)((k - i) % RING);
        n += snprintf(buf + n, sizeof(buf) - n, " %u t%u @%08x=%x", g_ring[slot].ordinal, g_ring[slot].thread,
                      g_ring[slot].caller, g_ring[slot].result);
    }
    hl_log_line("sw2xbox-crumb", buf);
}

static void soc_temp_check(void);
#ifdef SW2XBOX_VIDEO
/* Every 5 s, on the card at once (fsync): memory, threads, the guest's frame, the texture table, the
 * pipelines, the temperature. A run that stops without a word ends on this line: frames still moving
 * at the last one point to a kill, frames stuck to a hang; and the memory trend to the end. */
int main(int argc, char **argv);
static void alive_line(void)
{
    extern unsigned hle_sw2_tex_count(void), hle_sw2_pipe_count(void);
    extern unsigned long long hle_sw2_swap_count(void);
    extern int sw2_thread_count(void);
    extern void hl_log_flush(void);
    extern volatile int32_t g_sw2_soc_dc;
    extern uint32_t sw2_cpu_clock_read(void);
    char mem[80] = "";
    if (envIsSyscallHinted(0x29)) {    /* svcGetInfo: only when granted */
        u64 used = 0, total = 0;
        svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
        svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
        snprintf(mem, sizeof(mem), "process %llu of %llu MiB, ", (unsigned long long)(used >> 20),
                 (unsigned long long)(total >> 20));
    }
    /* the heap: mimalloc's (libounce), which mallinfo doesn't describe; guest RAM, the JIT's code,
     * Vulkan's memory (OunceVK allocates it with memalign) and thread stacks all come from it.
     * Free counts whole free 64 KiB units, so it is a lower bound. */
    static u64 low = ~0ull;
    const u64 htot = heapGetTotalSize(), hfree = heapGetFreeSize();
    low = hfree < low ? hfree : low;
    L("alive: %sheap free %llu of %llu MiB (lowest %llu), threads %d, swap %llu, vblanks %llu, "
      "textures %u, pipelines %u, SoC %d.%d C, CPU %u MHz (read back)", mem, (unsigned long long)(hfree >> 20),
      (unsigned long long)(htot >> 20), (unsigned long long)(low >> 20),
      sw2_thread_count(), hle_sw2_swap_count(), (unsigned long long)nc_dev_nv2a_vblanks(), hle_sw2_tex_count(),
      hle_sw2_pipe_count(), (int)(g_sw2_soc_dc / 10), (int)(g_sw2_soc_dc % 10), sw2_cpu_clock_read());
    extern void sw2_threads_cpu(char *, size_t, void *);
    static char th[640];
    sw2_threads_cpu(th, sizeof(th), (void *)main);   /* per-thread CPU since the last line (needs svcGetInfo) */
    if (th[0]) {
        L("alive: %s", th);
    }
    hl_log_flush();
}
#endif
static void stop_watch(void *arg)
{
    (void)arg;
    unsigned tick = 0;
    uint64_t temp_at = 0, alive_at = armGetSystemTick();
    while (__atomic_load_n(&g_stop_watch_on, __ATOMIC_ACQUIRE)) {
#ifdef SW2XBOX_VIDEO
        if (armTicksToNs(armGetSystemTick() - alive_at) >= 5000000000ull) {
            alive_at = armGetSystemTick();
            alive_line();
        }
#endif
        if (armTicksToNs(armGetSystemTick() - temp_at) >= 2000000000ull) {
            temp_at = armGetSystemTick();
            soc_temp_check();
        }
        const uint64_t save = g_sw2_save_vbl, vbl = nc_dev_nv2a_vblanks();
        const bool window = save && vbl - save < 20 * 120;
        if (window && tick % 2 == 0) {     /* every 100 ms, into the log (nxlink gets each line) */
            crumb_write(vbl);
        }
        if (!window || tick++ % 20 == 0) {
            struct stat st;
            if (stat(AGENT_DIR "/stop", &st) == 0) {
                remove(AGENT_DIR "/stop");
                __atomic_store_n(&g_stop_file, true, __ATOMIC_RELEASE);
                break;
            }
        }
        svcSleepThread(window ? 50000000ll : 1000000000ll);
    }
}

static void stop_watch_start(void)
{
    remove(AGENT_DIR "/stop");     /* one left from before this run doesn't end it */
    g_stop_file = false;
    g_stop_watch_on = true;
    if (R_FAILED(threadCreate(&g_stop_th, stop_watch, NULL, NULL, 0x10000, 0x20, -2)) ||
        R_FAILED(threadStart(&g_stop_th))) {
        g_stop_watch_on = false;
    }
}

static void stop_watch_end(void)
{
    if (g_stop_watch_on) {
        g_stop_watch_on = false;
        threadWaitForExit(&g_stop_th);
        threadClose(&g_stop_th);
    }
}

/* hakuX's device threads end (the next NRO is loaded into this process), then the GPU goes. */
static void devices_end(void)
{
    extern int sw2_threads_stop(unsigned timeout_ms, int *made);
    int made = 0;
    const int left = sw2_threads_stop(3000, &made);
    g_threads_left = left;
    L("device threads: %d made, %d still running after 3 s%s", made, left, left ? " (the next NRO is not safe)" : "");
#ifdef SW2XBOX_VIDEO
    if (!left) {
        sw2_video_exit();   /* no thread in the driver any more */
    }
#endif
}

static char g_image[512];   /* the image this process booted */
/* The title asked for another XBE (XLaunchNewImage), and this NRO can start again for it. */
static bool g_stopped_here;     /* the player, a limit or the system ended the run, not the title */
static bool relaunch_wanted(void)
{
    return !g_stopped_here && g_core.kernel.relaunch && g_image[0] && envHasNextLoad() && !g_threads_left && !getenv("SW2XBOX_NO_RELAUNCH");
}
/* listed: the front end's choice ("": none, the image is looked for here). */
static bool run_title(const Request *req, PadState *pad, const char *listed, char *why, size_t why_len)
{
    char image[512];
    if (listed[0]) {
        snprintf(image, sizeof(image), "%s", listed);
    } else if (!find_image(image, sizeof(image))) {
        snprintf(why, why_len, "no disc image in %s", ROM_DIR);
#ifdef SW2XBOX_VIDEO
        if (sw2_front_on()) {
            devices_end();
        }
#endif
        return false;
    }
    L("disc image: %s", image);
    snprintf(g_image, sizeof(g_image), "%s", image);
    nc_io_set_hdd_root(getenv("SW2XBOX_HDD") ? getenv("SW2XBOX_HDD") : APP_DIR "/hdd");   /* tests: another hdd */
    const int fd = open(image, O_RDONLY);
    if (fd < 0) {
        snprintf(why, why_len, "the image can't be opened (%s)", strerror(errno));
#ifdef SW2XBOX_VIDEO
        if (sw2_front_on()) {
            g_again = sw2_front_ended(why);
            devices_end();
        }
#endif
        return false;
    }
#ifdef SW2XBOX_VIDEO
    if (sw2_front_on() && !listed[0]) {
        sw2_front_game(image);      /* a request's image: its menu, stats and controls */
    }
    sw2_video_init(APP_DIR "/hle");
    {   /* a screen from the start until the presenter takes the window (video.c closes it) */
        /* r91/r92: a libnx framebuffer on the window before Vulkan's swapchain stayed on screen
         * over the game even once closed: no boot screen until it's drawn through Vulkan */
        extern void sw2_video_boot_screen(void);
        if (getenv("SW2XBOX_BOOTSCREEN")) {
            sw2_video_boot_screen();
        }
    }
#endif
    nc_kcall_observer = kcall_observer;
#ifdef SW2XBOX_VIDEO
    nc_kcall_pre_observer = kcall_pre;
#endif
#ifdef SW2XBOX_VIDEO
    {   /* the title's mods on the SD card (mods_sw2.c, the video build): the manifest the core reads */
        extern void sw2_mods_prepare(int fd);
        sw2_mods_prepare(fd);
    }
#endif
    L("boot: nc_core_boot");
    if (!nc_core_boot(&g_core, fd)) {
        snprintf(why, why_len, "boot failed: %s", hl_fatal_text());
        L("%s", why);
#ifdef SW2XBOX_VIDEO
        if (sw2_front_on()) {
            g_again = sw2_front_ended(why);
            devices_end();
        }
#endif
        return false;
    }
    log_title(&g_core);

    Thread t;
    /* Core 1 and a step below the main thread: on the main thread's core, at its priority,
     * the JIT ran unpreempted and the main loop (limits, +, the log) waited minutes. */
    Result rc = threadCreate(&t, cpu_thread, &g_core, NULL, 8u << 20, 0x2D, 1);
    if (R_FAILED(rc)) {
        snprintf(why, why_len, "no guest CPU thread (rc %x)", rc);
#ifdef SW2XBOX_VIDEO
        if (sw2_front_on()) {
            g_again = sw2_front_ended(why);
        }
        devices_end();
#endif
        return false;
    }
    L("guest starts: %u s limit%s; + stops it", req->seconds, req->idle ? ", or idle" : "");
    /* SW2XBOX_NODIM=1: the system told media plays while the title runs, so the screen doesn't
     * dim and the console doesn't sleep without input (attract demos, cutscenes, unattended runs;
     * an idle-time sleep ended run hp2). Off by default until tried; its result only logged. */
    const bool nodim = getenv("SW2XBOX_NODIM") && !strcmp(getenv("SW2XBOX_NODIM"), "1");
    if (nodim) {
        g_nodim = true;
        sw2_nodim_pause(false);
    }
    if (req->idle) {
        L("  (stops %u s after the last kernel call)", req->idle);
    }
    uint64_t last_kcalls = 0, last_kcall_ms = now_ms();
    hl_log_running(true);
#ifdef SW2XBOX_VIDEO
    if (req->osd != 2) {               /* 2 (unset): the saved setting */
        sw2_video_osd_set(req->osd != 0);
    }
#endif
    const uint64_t t0 = now_ms();
    uint64_t next_summary = t0 + 1000, stop_at = 0;
    stop_watch_start();
    bool stopping = false, leaving = false;    /* leaving: the system ends the app, no list after */
    threadStart(&t);
    while (!g_cpu_done) {
#ifdef SW2XBOX_VIDEO
        sw2_video_frame();      /* one refresh, paced by the swapchain */
#else
        svcSleepThread(50000000ll);
#endif
        padUpdate(pad);
        const uint64_t now = now_ms();
        {   /* (put aside by the system, or stuck: either says something about how a run ended) */
            static uint64_t before;
            if (before && now - before > 3000) {
                L("the main loop stood still for %.1f s", (double)(now - before) / 1000.0);
            }
            before = now;
        }
#ifdef SW2XBOX_VIDEO
        {   /* bring-up: guest RAM 40 s in (the frames Halo draws from), for FTP */
            static bool dumped;
            if (!dumped && req->dump && now - t0 >= req->dump * 1000ull) {
                dumped = true;
                FILE *f = fopen(APP_DIR "/ram.bin", "wb");
                const size_t n = f ? fwrite(g_core.vm.ram, 1, g_core.vm.ram_size, f) : 0;
                if (f) {
                    fclose(f);
                }
                L("guest RAM dump: %zu of %u bytes to ram.bin (%llu ms)", n, g_core.vm.ram_size,
                  (unsigned long long)(now_ms() - now));
            }
        }
#endif
#ifdef SW2XBOX_VIDEO
        {   /* the settings menu (L + R + -): while it's open the game gets a released pad */
            extern bool sw2_video_menu(PadState *pad);
            if (sw2_front_on()) {   /* its menu, controls, players 2-4 and vibration */
                NcPadState s;
                sw2_front_input(pad, &s);
                pad_give(pad, &s);
            } else if (sw2_video_menu(pad)) {
                const NcPadState none = {0};
                nc_pad_set(0, &none);
            } else {
                pad_to_guest(pad);
            }
        }
#else
        pad_to_guest(pad);
#endif
#ifdef SW2XBOX_VIDEO
        {   /* L + R + d-pad up together (edge-triggered): the display mode, 60 Hz / 120 Hz / VRR */
            extern void sw2_video_cycle_mode(void);
            static bool mode_was;
            const u64 combo = HidNpadButton_L | HidNpadButton_R | HidNpadButton_Up;
            const bool mode_now = (padGetButtons(pad) & combo) == combo;
            if (mode_now && !mode_was) {
                sw2_video_cycle_mode();
            }
            mode_was = mode_now;
        }
#endif
        const char *reason = NULL;
        if ((padGetButtons(pad) & (HidNpadButton_Plus | HidNpadButton_Minus)) == (HidNpadButton_Plus | HidNpadButton_Minus)) {
            reason = "+ and - pressed";
#ifdef SW2XBOX_VIDEO
        } else if (sw2_front_quit_wanted()) {
            reason = "quit from the menu";
#endif
        } else if (__atomic_load_n(&g_stop_file, __ATOMIC_ACQUIRE)) {
            reason = "stop file";
        } else if (req->seconds && now - t0 >= (uint64_t)req->seconds * 1000u) {   /* 0: no limit (play) */
            reason = "time limit";
        } else if (!appletMainLoop()) {
            reason = "the system asked the app to exit";
            leaving = true;
        } else if (req->idle) {
            const uint64_t k = __atomic_load_n(&g_kcalls, __ATOMIC_RELAXED);
            if (k != last_kcalls) {
                last_kcalls = k, last_kcall_ms = now;
            } else if (now - last_kcall_ms >= (uint64_t)req->idle * 1000u) {
                reason = "no kernel calls for the idle limit";
            }
        }
        if (reason && !stopping) {
            stopping = true;
#ifdef SW2XBOX_VIDEO
            extern void nc_pause_set(bool on);
            nc_pause_set(false);    /* a menu that paused it: the guest must run to stop */
#endif
            stop_at = now;
            L("stopping the guest: %s", reason);
            stop_guest(&g_core, reason);
        }
        if (stopping && !g_cpu_done && now - stop_at > 2000 && (now - stop_at) % 2000 < 50) {
            nc_cpu_request_interrupt(g_core.cpu); /* again, in case the first was taken already */
        }
        if (stopping && now - stop_at > 15000) {
            L("the guest CPU did not stop within 15 s");
            break;
        }
        if (now >= next_summary) {
            next_summary += 1000;
            char when[32];
            snprintf(when, sizeof(when), "t+%llus", (unsigned long long)((now - t0) / 1000));
            kcall_summary(when);
            kcall_ring_tail(when);
            if ((now - t0) / 1000 % 30 == 0) {
                blockprof_dump(when);
            }
        }
    }
    if (nodim) {
        sw2_nodim_pause(true);
        g_nodim = false;
    }
    hl_log_running(false);
    const bool joined = g_cpu_done;
    if (joined) {
        threadWaitForExit(&t);
        threadClose(&t);
    }
    snprintf(why, why_len, "%s", g_core.kernel.stop ? g_core.kernel.stop_reason : "guest executed HLT");
    L("guest stopped after %.1f s: %s", (now_ms() - t0) / 1000.0, why);
    g_stopped_here = stopping;
#ifdef SW2XBOX_VIDEO
    if (sw2_front_on()) {
        if (relaunch_wanted()) {
            sw2_front_relaunching();    /* its list starts the same game at once */
        }
        g_again = sw2_front_ended(stopping ? NULL : why) && !leaving;
    }
#endif
    kcall_summary("at stop");
    blockprof_dump("at stop");
    kcall_dump_ring();
    nc_kernel_dump_recent(-1);
    nc_kernel_dump_threads(&g_core.kernel, -1);
    if (joined) {
        /* The clock and device threads run on (detached) and ask the CPU for interrupts:
         * off it first (the clock thread under its lock; the device threads may be in
         * the middle of one: a pause for them), then free it. */
        L("freeing the JIT: detaching the clock and device threads");
        nc_kernel_clock_detach();
        nc_irq_detach();
        svcSleepThread(100000000ll);
        L("freeing the JIT");
        nc_cpu_destroy(g_core.cpu);
        g_core.cpu = NULL;
    }
    devices_end();
    stop_watch_end();
    hl_log_flush();
    return joined;
}

/* --------------------------------------------------------------- the agent */

static char g_run_id[64];   /* the request this process ran (agent_wait) */

#ifdef SW2XBOX_VIDEO
/* The driver's exit hook, which libnx calls at the exit: here first, for the log, and before the waiting loop, whose
 * screen needs the process's one GPU session for itself (cpuwinOpen failed while the driver had it: 0x2559).
 * Once: afterwards the session is the waiting screen's, which libnx closes. */
static void gpu_close(void)
{
    extern void __nx_gpu_exit(void);
    static bool done;
    if (done) {
        return;
    }
    if (g_threads_left) {
        L("exit: GPU driver STILL OPEN (device threads left)");
        return;
    }
    done = true;
    const uint64_t gt = now_ms();
    L("exit: closing the GPU driver");
    hl_log_flush();
    /* It gives no result, and leaves everything open where a step fails: closed is when nvservices' session is. */
    int tries = 0;
    do {
        if (tries) {
            svcSleepThread(100000000ll);
        }
        __nx_gpu_exit();
    } while (serviceIsActive(nvGetServiceSession()) && ++tries < 20);
    const bool gpu_open = serviceIsActive(nvGetServiceSession());
    L("exit: GPU driver %s in %u ms, %d more tries", gpu_open ? "STILL OPEN" : "closed", (unsigned)(now_ms() - gt), tries);
}
#endif

static void agent_wait_loop(PadState *pad, const char *self);

static void agent_wait(PadState *pad, const char *self)
{
#ifdef SW2XBOX_VIDEO
    extern void sw2_video_wait_screen(const char *, const char *);
    extern void sw2_video_wait_screen_off(void);
    sw2_video_wait_screen("SW2XBOX test loader: waiting for the next test.", "Press + and - together to return to the menu.");
#endif
    agent_wait_loop(pad, self);
#ifdef SW2XBOX_VIDEO
    sw2_video_wait_screen_off();
#endif
}

static void agent_wait_loop(PadState *pad, const char *self)
{
    /* r181: + and - together go back to the menu; so does a wait with no request for
     * SW2XBOX_LOOP_IDLE minutes (default 3; 0 = never), and a wait whose screen could not be drawn
     * (no framebuffer: nobody should face a blank screen they cannot leave). NetLoader can be
     * reopened from the Mac (tools/remote-start.sh), so leaving costs a queue nothing. */
    const char *idle_env = getenv("SW2XBOX_LOOP_IDLE");
    const unsigned idle_min = idle_env ? (unsigned)atoi(idle_env) : 3;
    const u64 t0 = armGetSystemTick();
#ifdef SW2XBOX_VIDEO
    extern bool sw2_video_wait_screen_failed(void);
    if (sw2_video_wait_screen_failed() && !getenv("SW2XBOX_LOOP_BLIND")) {
        L("agent: the waiting screen could not be drawn: back to the menu instead of waiting blind");
        return;
    }
#endif
    L("agent: waiting for %s/request.json (+ and - exit; idle exit after %u min)", AGENT_DIR, idle_min);
    hl_log_flush();
    unsigned beat = 0;
    char last_id[64] = "";
    Request r;
    /* The run just done is the one this process started with (g_run_id); a request
     * written meanwhile (the next one queued) runs at once. */
    snprintf(last_id, sizeof(last_id), "%s", g_run_id);
    for (;;) {
        if (!appletMainLoop()) {
            return;
        }
        padUpdate(pad);
        const u64 waited_ms = armTicksToNs(armGetSystemTick() - t0) / 1000000;
        /* + and - together, as in a game (+ alone is the game's Start). A new press, and not in the
         * first second: both still held from the run's own stop don't count */
        const u64 both = HidNpadButton_Plus | HidNpadButton_Minus;
        if (waited_ms > 1000 && (padGetButtons(pad) & both) == both && (padGetButtonsDown(pad) & both)) {
            L("agent: + and - pressed, back to the menu");
            return;
        }
        if (idle_min && waited_ms > (u64)idle_min * 60000) {
            L("agent: no request for %u min, back to the menu", idle_min);
            write_text(AGENT_DIR "/idle-exit", "the loop went back to the menu after its idle limit\n");   /* not finished: a run's line stays there */
            return;
        }
        if (beat % 20 == 0) {
            char hb[160];
            snprintf(hb, sizeof(hb), "%u %s\n", beat / 20, self);
            write_text(AGENT_DIR "/heartbeat", hb);
        }
        beat++;
        if (read_request(&r) && strcmp(r.id, last_id)) {
            snprintf(last_id, sizeof(last_id), "%s", r.id);
            L("agent: request %s: action '%s' nro '%s'", r.id, r.action, r.nro);
            if (!strcmp(r.action, "sleep")) {
                char done[128];
                snprintf(done, sizeof(done), "done %s sleeping\n", r.id);
                write_text(AGENT_DIR "/finished", done);
                hl_log_flush();
                const Result rc = appletRequestToSleep();
                L("agent: sleep request: rc %x", rc);
                hl_log_flush();
            } else if (!strcmp(r.action, "exit")) {
                char done[128];
                snprintf(done, sizeof(done), "done %s exiting\n", r.id);
                write_text(AGENT_DIR "/finished", done);
                return;
            } else if (r.nro[0] && g_threads_left) {
                char done[160];
                snprintf(done, sizeof(done), "cannot %s: %d device threads still run (exit with + and -)\n", r.id, g_threads_left);
                write_text(AGENT_DIR "/finished", done);
            } else if (r.nro[0]) {
                char next[256];
                snprintf(next, sizeof(next), AGENT_DIR "/%s", r.nro);
                struct stat st;
                L("agent: looking for %s", next);   /* r118: the loop stalled after reading a request */
                hl_log_flush();
                int tries = 0;
                while (stat(next, &st) != 0 && ++tries < 10) {   /* r107: just uploaded over FTP, not seen at once */
                    svcSleepThread(1000000000ll);
                }
                L("agent: %s %s (%d tries)", next, tries < 10 ? "found" : "missing", tries);
                hl_log_flush();
                if (tries >= 10) {
                    char done[200];
                    snprintf(done, sizeof(done), "cannot %s: no %s\n", r.id, next);
                    write_text(AGENT_DIR "/finished", done);
                    continue;
                }
                char argv[300];
                snprintf(argv, sizeof(argv), "\"%s\"", next);
                const Result rc = envSetNextLoad(next, argv);
                if (R_SUCCEEDED(rc)) {
                    L("agent: handing over to %s", next);
                    remove(AGENT_DIR "/heartbeat");
                    return;
                }
                char done[200];
                snprintf(done, sizeof(done), "cannot %s: next-load request failed (rc %x)\n", r.id, rc);
                write_text(AGENT_DIR "/finished", done);
            }
        }
        svcSleepThread(100000000ll);
    }
}

/* The CPU clock while the title runs: the CPU's highest rate through the clock service, GPU and
 * memory left alone (SW2PS2's "Maximum", from OunceSX2). The settings menu's "CPU clock"
 * (settings.json "cpu_clock", default max; SW2XBOX_CPU=max / stock over it) calls
 * sw2_cpu_clock_set. clkrst exists on Switch 2 (HEN grants it to homebrew: the ovrclock plugin and
 * SW2PS2 use it), so its lookup can't stall HEN's SM proxy; a refusal is only an error, logged.
 * The startup rate comes back when the run ends, and when the SoC passes 80 C (stop_watch). */
static uint32_t g_cpu_prev_hz;
static Mutex g_cpu_lock;
volatile uint32_t g_sw2_cpu_mhz;        /* the rate last set or read (the overlay) */
volatile int32_t g_sw2_soc_dc = -10000; /* the SoC's temperature in tenths of a degree (-10000: unknown) */
static volatile bool g_cpu_hot;         /* past 80 C this run: held at stock */
static bool g_cpu_forced;   /* r191: SW2XBOX_CPU_MHZ set the rate: the setting leaves it alone */
void sw2_cpu_clock_set(bool max)
{
    mutexLock(&g_cpu_lock);
    if (g_cpu_forced) {   /* (the run's end clears it first, for the restore) */
        mutexUnlock(&g_cpu_lock);
        return;
    }
    if (max && g_cpu_hot) {
        L("clock: CPU stays at stock (the SoC passed 80 C this run)");
        max = false;
    }
    if (max == (g_cpu_prev_hz != 0)) {
        mutexUnlock(&g_cpu_lock);
        return;
    }
    Result rc = clkrstInitialize();
    if (R_FAILED(rc)) {
        L("clock: clkrst unavailable (rc %x)", rc);
        mutexUnlock(&g_cpu_lock);
        return;
    }
    ClkrstSession cpu;
    rc = clkrstOpenSession(&cpu, PcvModuleId_CpuBus, 3);
    if (R_FAILED(rc)) {
        L("clock: no CPU session (rc %x)", rc);
        clkrstExit();
        mutexUnlock(&g_cpu_lock);
        return;
    }
    uint32_t now = 0, after = 0;
    clkrstGetClockRate(&cpu, &now);
    if (max) {
        uint32_t rates[32] = {0}, mx = 0;
        s32 n = 0;
        PcvClockRatesListType type = PcvClockRatesListType_Invalid;
        if (R_SUCCEEDED(clkrstGetPossibleClockRates(&cpu, rates, 32, &type, &n)) && n > 0) {
            if (type == PcvClockRatesListType_Range && n >= 2) {
                mx = rates[1];
            } else {
                for (int i = 0; i < n && i < 32; i++) {
                    mx = rates[i] > mx ? rates[i] : mx;
                }
            }
        }
        rc = mx > now ? clkrstSetClockRate(&cpu, mx) : 0;
        if (mx > now && R_SUCCEEDED(rc)) {
            g_cpu_prev_hz = now;
        }
        clkrstGetClockRate(&cpu, &after);
        L("clock: CPU %u -> %u MHz (highest %u, rc %x)", now / 1000000, after / 1000000, mx / 1000000, rc);
    } else {
        rc = clkrstSetClockRate(&cpu, g_cpu_prev_hz);
        clkrstGetClockRate(&cpu, &after);
        L("clock: CPU %u MHz, restored to %u MHz (rc %x)", now / 1000000, after / 1000000, rc);
        g_cpu_prev_hz = 0;
    }
    g_sw2_cpu_mhz = after / 1000000;
    clkrstCloseSession(&cpu);
    clkrstExit();
    mutexUnlock(&g_cpu_lock);
}

/* r191: SW2XBOX_CPU_MHZ=N (tests): the CPU at N MHz for the run, read back and logged, whatever else set it
 * (the ovrclock plugin left 1702 MHz between runs, so "stock" runs weren't); restored at the run's end
 * (sw2_cpu_clock_set(false)). */
static void cpu_clock_force(uint32_t mhz)
{
    mutexLock(&g_cpu_lock);
    if (R_SUCCEEDED(clkrstInitialize())) {
        ClkrstSession cpu;
        if (R_SUCCEEDED(clkrstOpenSession(&cpu, PcvModuleId_CpuBus, 3))) {
            uint32_t now = 0, after = 0;
            clkrstGetClockRate(&cpu, &now);
            const Result rc = clkrstSetClockRate(&cpu, mhz * 1000000u);
            clkrstGetClockRate(&cpu, &after);
            if (R_SUCCEEDED(rc) && !g_cpu_prev_hz) {
                g_cpu_prev_hz = now;
            }
            g_cpu_forced = R_SUCCEEDED(rc);
            g_sw2_cpu_mhz = after / 1000000;
            L("clock: CPU %u -> %u MHz forced (asked %u, rc %x)", now / 1000000, after / 1000000, mhz, rc);
            clkrstCloseSession(&cpu);
        }
        clkrstExit();
    }
    mutexUnlock(&g_cpu_lock);
}

/* The CPU's rate now, read back from clkrst (MHz; 0: unreadable): the alive line's, so a run shows the clock it
 * really ran at, whatever set it (our setting, SW2XBOX_CPU, or another program such as an overclock plugin). */
uint32_t sw2_cpu_clock_read(void)
{
    mutexLock(&g_cpu_lock);
    uint32_t hz = 0;
    if (R_SUCCEEDED(clkrstInitialize())) {
        ClkrstSession cpu;
        if (R_SUCCEEDED(clkrstOpenSession(&cpu, PcvModuleId_CpuBus, 3))) {
            clkrstGetClockRate(&cpu, &hz);
            clkrstCloseSession(&cpu);
        }
        clkrstExit();
    }
    mutexUnlock(&g_cpu_lock);
    return hz / 1000000;
}

/* stop_watch, every 2 s: the SoC's temperature (ts, as the ovrclock plugin reads it); past 80 C the
 * CPU goes back to stock for the rest of the run. */
static int g_soc_state;     /* 0: not open yet, 1: open, 2: unavailable */
static TsSession g_soc;
static void soc_temp_end(void)      /* (after stop_watch_end: its thread reads it) */
{
    if (g_soc_state == 1) {
        tsSessionClose(&g_soc);
        tsExit();
    }
    g_soc_state = 0;
}

static void soc_temp_check(void)
{
    if (g_soc_state == 0) {
        g_soc_state = R_SUCCEEDED(tsInitialize()) && R_SUCCEEDED(tsOpenSession(&g_soc, TsDeviceCode_LocationExternal)) ? 1 : 2;
        if (g_soc_state == 2) {
            L("clock: no SoC temperature (ts)");
        }
    }
    float c = 0;
    if (g_soc_state != 1 || R_FAILED(tsSessionGetTemperature(&g_soc, &c)) || c < -100 || c > 200) {
        return;
    }
    g_sw2_soc_dc = (int32_t)(c * 10);
    if (c >= 80 && !g_cpu_hot) {
        g_cpu_hot = true;
        L("clock: SoC at %.1f C: the CPU back to stock for this run", c);
        sw2_cpu_clock_set(false);
    }
}

#define EXIT_DONE "exit: all closed"
#define AGENT_LOG "agent: the run's log is closed"
#define PREV_LOG APP_DIR "/previous-" LOG_NAME
/* How the start before this one ended, from the end of its log: an error at a start can come from what the last
 * one left behind. */
static const char *previous_end(void)
{
    static char tail[8192];
    FILE *f = fopen(PREV_LOG, "rb");
    if (!f) {
        return "unknown (no log)";
    }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, size > (long)sizeof(tail) - 1 ? size - ((long)sizeof(tail) - 1) : 0, SEEK_SET);
    const size_t n = fread(tail, 1, sizeof(tail) - 1, f);
    fclose(f);
    for (size_t i = 0; i < n; i++) {
        tail[i] = tail[i] ? tail[i] : ' ';
    }
    tail[n] = 0;
    if (strstr(tail, AGENT_LOG)) {
        return strstr(tail, "still running:") ? "NOT clean (device threads were left)" : "an agent run, clean to its end";
    }
    return !strstr(tail, EXIT_DONE) ? "NOT clean (no end in its log: a crash, or closed from HOME)"
           : strstr(tail, "STILL OPEN") ? "NOT clean (the GPU driver stayed open)"
           : strstr(tail, "still running:") ? "NOT clean (device threads were left)" : "clean";
}

/* What the system does with the app, for a log that ends without the app's own end: put aside (HOME, sleep), back,
 * asked to close. */
static void on_applet(AppletHookType hook, void *param)
{
    (void)param;
    if (hook == AppletHookType_OnFocusState) {
        const AppletFocusState f = appletGetFocusState();
        L("system: %s", f == AppletFocusState_InFocus ? "the app is in front" :
          f == AppletFocusState_OutOfFocus ? "something is in front of the app" : "in the background (HOME, or asleep)");
    } else if (hook == AppletHookType_OnResume) {
        L("system: back from HOME or sleep");
    } else if (hook == AppletHookType_OnExitRequest) {
        L("system: asked to close");
    }
}

int main(int argc, char **argv)
{
    {
        extern void sw2_thread_name_self(const char *);
        sw2_thread_name_self("main");
    }
    socketInitializeDefault();
    const int nx = nxlinkStdio();
    make_dirs();
    remove(PREV_LOG);
    rename(APP_DIR "/" LOG_NAME, PREV_LOG);
    hl_log_open(APP_DIR "/" LOG_NAME, nx >= 0);
    const char *self = argc > 0 && argv[0] ? argv[0] : "?";
    L("SW2XBOX %s, built %s %s, nxlink %s, started as %s", VERSION, __DATE__, __TIME__, nx >= 0 ? "on" : "off", self);

    L("previous exit: %s", previous_end());
    {   /* (a console that was started again since the last log: its own error, not only the app's) */
        const time_t t = time(NULL);
        L("clock: %lld, the console up for %llu s", (long long)t,
          (unsigned long long)(armTicksToNs(armGetSystemTick()) / 1000000000ull));
    }
    static AppletHookCookie cookie;
    appletHook(&cookie, on_applet, NULL);

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    padUpdate(&pad);

    Request req;
    g_play = !strstr(self, "/sw2xbox/agent/");
    {   /* r191: the last run ended in a relaunch (XLaunchNewImage: a disc's menu starting one of its games, a
         * launcher its game): this process boots the XBE it named, from the same image (hakuX's relaunch.bin
         * and kept memory are files, made for a core started again) */
        FILE *rf = fopen(APP_DIR "/relaunch-image.txt", "r");
        if (rf) {
            if (fgets(g_relaunch_image, sizeof(g_relaunch_image), rf)) {
                g_relaunch_image[strcspn(g_relaunch_image, "\r\n")] = 0;
            }
            fclose(rf);
            remove(APP_DIR "/relaunch-image.txt");
            if (g_relaunch_image[0]) {
                nc_core_set_relaunch(true);
                L("relaunch: booting the XBE the last title named, from %s", g_relaunch_image);
            }
        }
    }
    g_play_pad = &pad;
    if (g_play) {   /* from the homebrew menu: no request, the game until + and - */
        memset(&req, 0, sizeof(req));
        snprintf(req.id, sizeof(req.id), "play");
        req.osd = 2;
        L("started from the homebrew menu: play (agent/request.json not read)");
    } else if (!read_request(&req)) {
        snprintf(req.id, sizeof(req.id), "boot");
        req.seconds = 60;
        req.idle = 0;
        req.smc[0] = 0;
        req.stage[0] = 0;
        req.env[0] = 0;
    }
    /* read by nc_cpu_create (NC_SMC=none: no per-instruction code checks) */
    setenv("NC_SMC", req.smc[0] ? req.smc : "watch", 1);
    for (char *p = req.env, *q; *p; p = q) {
        q = strchr(p, ';');
        q = q ? (*q = 0, q + 1) : p + strlen(p);
        char *eq = strchr(p, '=');
        if (eq) {
            *eq = 0;
            setenv(p, eq + 1, 1);
            L("request env %s=%s", p, eq + 1);
        }
    }
    if (!g_play && getenv("SW2XBOX_PLAY")) {    /* the test build to be used by hand: as from the homebrew menu */
        g_play = true;
        req.seconds = req.idle = 0;
        req.osd = 2;
        L("the request says play: the list, no time limit");
    }
    hl_log_stream_open();     /* SW2XBOX_LOGSTREAM from the request: the lines to the Mac too */
    if (getenv("SW2XBOX_CPU_MHZ") && atoi(getenv("SW2XBOX_CPU_MHZ")) > 0) {
        cpu_clock_force((uint32_t)atoi(getenv("SW2XBOX_CPU_MHZ")));
    }
    L("request %s: %u s, code checks %s", req.id, req.seconds, req.smc[0] ? req.smc : "watch");
    char why[600];
#ifdef SW2XBOX_VIDEO
    if (req.stage[0]) {
        setenv("SW2_STAGE", req.stage, 1);
        L("stage %s", req.stage);
    }
    if (!strcmp(req.stage, "present")) {
        extern bool sw2_video_display_test(unsigned seconds, PadState *pad, char *why, size_t why_len);
        sw2_video_display_test(req.seconds, &pad, why, sizeof(why));
    } else
#endif
    snprintf(g_run_id, sizeof(g_run_id), "%s", req.id);
    char image[512] = "";
    bool chosen = true;     /* false: the list was left without a game */
#ifdef SW2XBOX_VIDEO
    if (strcmp(req.stage, "present") && !getenv("SW2XBOX_NOFRONT") && sw2_video_front_open(self) &&
        (g_play || getenv("SW2XBOX_FRONT"))) {      /* SW2XBOX_FRONT: a test of the list */
        chosen = sw2_front_run(image, sizeof(image));
        if (g_relaunch_image[0] && strcmp(image, g_relaunch_image)) {
            L("relaunch: dropped (%s was chosen)", chosen ? image : "nothing");
            nc_core_set_relaunch(false);
        }
        if (chosen) {
            sw2_video_front_loading();
        }
    }
#endif
    if (!chosen) {
        snprintf(why, sizeof(why), "the list was closed");
#ifdef SW2XBOX_VIDEO
        devices_end();      /* the list's frames can have started hakuX threads: none may outlive this NRO */
#endif
    } else if (!hl_selftest()) {
        snprintf(why, sizeof(why), "the JIT self-test failed: the title was not started");
        L("%s", why);
#ifdef SW2XBOX_VIDEO
        if (sw2_front_on()) {
            sw2_front_ended(NULL);
            sw2_front_forget_next();    /* it would fail again */
            devices_end();
        }
#endif
    } else {
#ifndef SW2XBOX_VIDEO
        if (getenv("SW2XBOX_CPU") && !strcmp(getenv("SW2XBOX_CPU"), "max")) {
            sw2_cpu_clock_set(true);   /* the video build: sw2_video_init, from its settings */
        }
#endif
        run_title(&req, &pad, image, why, sizeof(why));
        nc_io_write_drain();   /* the cache writes still queued, on the card before the app goes */
        g_cpu_forced = false;
        sw2_cpu_clock_set(false);
    }
    if (relaunch_wanted()) {
        /* r191: the title relaunched into another XBE: this NRO again, which boots it (the agent's request,
         * still in place, applies again; the run's finish line comes from the relaunched title) */
        write_text(APP_DIR "/relaunch-image.txt", g_image);
        static char args[600];
        snprintf(args, sizeof(args), "\"%s\" relaunch", self);
        const Result rc = envSetNextLoad(self, args);
        L("relaunch: %s again for the next XBE (rc %x)", self, rc);
        if (R_SUCCEEDED(rc)) {
#ifdef SW2XBOX_VIDEO
            if (!g_play && !getenv("SW2XBOX_FRONT")) {
                sw2_front_forget_next();    /* (no list in the next start: the player's next list would start this game) */
            }
            extern void sw2_audio_exit(void);
            sw2_audio_exit();
            soc_temp_end();
            gpu_close();
#endif
            L(EXIT_DONE);
            hl_log_close();
            socketExit();
            return 0;
        }
        remove(APP_DIR "/relaunch-image.txt");
    }
    char done[800];
    snprintf(done, sizeof(done), "done %s %s\n", req.id, why);
    write_text(AGENT_DIR "/finished", done);
    L("finished: %s", why);

#ifdef SW2XBOX_VIDEO
    if (g_again && g_play && !g_threads_left) {     /* back to the list: a fresh start of this NRO (the core boots once) */
        char argv2[300];
        snprintf(argv2, sizeof(argv2), "\"%s\"", self);
        const Result rc = envSetNextLoad(self, argv2);
        L("starting %s again for the list (rc %x)", self, rc);
        if (R_FAILED(rc)) {
            sw2_front_forget_next();
        }
    } else if (g_again) {
        sw2_front_forget_next();
    }
#endif
    /* a hand-play run's + and - (request "menu": 1): back to hbmenu, as the player expects,
     * not the agent loop's screen (whoever queues the next run sends it through NetLoader) */
    const bool to_menu = req.menu && !strcmp(why, "+ and - pressed");
    if (to_menu) {
        L("agent: + and - in a hand-play run: back to hbmenu");
    }
    if (!g_play && !to_menu && envHasNextLoad()) {   /* (play: back to the homebrew menu) */
        extern void hl_log_switch(const char *path);
        L(AGENT_LOG "; the agent loop logs to agent.log");
        hl_log_switch(APP_DIR "/agent.log");
#ifdef SW2XBOX_VIDEO
        gpu_close();
#endif
        agent_wait(&pad, self);
    }
    L("exit");
#ifdef SW2XBOX_VIDEO
    {
        extern void sw2_audio_exit(void);
        sw2_audio_exit();
    }
#endif
    soc_temp_end();
#ifdef SW2XBOX_VIDEO
    gpu_close();
#endif
    L(EXIT_DONE);
    hl_log_close();
    socketExit();
    return 0;
}
