/*
 * SW2XBOX video: the HLE GPU's front frame on the Switch 2 screen.
 *
 * hakuX's presenter (hw/xbox/hle/vk/swapchain.c) draws into a window it gets each refresh;
 * here that window is libnx's default NWindow (one owner for the process's life), its
 * surface made through VK_NN_vi_surface, and the Vulkan loader OunceVK's. The main loop
 * calls sw2_video_frame instead of sleeping: one present a refresh, letterboxed 4:3.
 * At exit (after the device threads have ended) the device and instance go.
 */
#include <switch.h>

#include "hw/xbox/hle/vk/display.h"
#include "hw/xbox/hle/vk/swapchain.h"
#include "hw/xbox/hle/vk/vkdev.h"
#include "hw/xbox/hle/vk/back_int.h"
#include "hw/xbox/hle/vk/compat.h"
#include "native/core/core.h"
#include "native/dev/dev.h"
extern uint64_t hle_host_vblank_count(void);

#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "front.h"
#include "front_vk.h"

#define APP_DIR_VIDEO "sdmc:/switch/sw2xbox"

/* OunceVK's loader entry, renamed in the Makefile (volk takes everything else from it) */
extern PFN_vkVoidFunction ovk_vkGetInstanceProcAddr(VkInstance instance, const char *name);
extern void nc_hle_set_vk_loader(void *gipa);

static NWindow *g_win;
volatile uint32_t g_sw2_prebuild_ok, g_sw2_prebuild_ms;   /* pipeasync.c, once the precompile is done */

/* The display mode: 0 60 Hz fixed, 1 the highest fixed rate (120 Hz handheld), 2 VRR. In the
 * fixed modes every refresh is presented and its vsync drives the emulated vblank; with VRR
 * the vblank runs on its own clock and each new picture is presented the moment it comes
 * (shown twice, evenly spaced, below the panel's range). */
static struct {
    bool known, docked, vrr;
    u32 hz, level, w, h;
    unsigned settle;        /* polls since the last change (VI2 picks the mode at a present) */
    unsigned wait_4k;       /* polls below 120 Hz before a 4K window: 3, 10 after 60 Hz was left (the TV's change takes time) */
    unsigned vrr_after;     /* polls until VRR is asked (after fixed 120 Hz at the start) */
    bool tried_4k;
    volatile bool redo;     /* 60 Hz chosen or left: the window's size is chosen again (out_redo) */
} g_out;

static volatile int g_mode = 2;
static int g_disp = 2;      /* the mode chosen (g_mode: the one asked now; VRR goes by fixed 120 Hz first, out_poll) */
static const char *const k_mode_name[3] = {"60 Hz", "120 Hz", "VRR"};

static bool g_keep;        /* SW2XBOX_DISPLAY=keep (test runs): the screen's mode is left as it is, nothing asked */

static bool motion_wanted(void);
/* The mode to ask for: the one chosen, or fixed 120 Hz while black frame insertion or frame generation is on. */
static int mode_now(void)
{
    return motion_wanted() ? 1 : g_disp;
}

static void set_mode(int m)
{
    Result r1 = 0, r2 = 0;
    if (g_keep) {
        if (g_mode != m || !g_out.known) {
            nc_log("sw2xbox-video", "video: the screen's mode is kept (SW2XBOX_DISPLAY=keep); paced as %s", k_mode_name[m]);
        }
        g_mode = m;
        return;
    }
    if ((m == 0) != (g_mode == 0)) {
        g_out.redo = true;
    }
    if (m == 0) {
        r1 = nwindowSetVrr(g_win, false);
        r2 = nwindowSetSwapInterval(g_win, 1);
    } else if (m == 1) {
        r1 = nwindowSetFrameRates(g_win, 0, 0, false);
    } else {
        r1 = nwindowSetFrameRates(g_win, 0, 0, true);
    }
    g_mode = m;
    {
        Vi2Display *d = NULL;
        if (g_out.known && R_SUCCEEDED(nwindowGetVi2Display(g_win, &d)) && d) {
            vi2SetDisplayVrrCapability(d, m == 2);
            vi2SetDisplay120HzCapability(d, m != 0);
        }
    }
    nc_log("sw2xbox-video", "video: display mode %s (rc %x %x): asked 120 Hz %s, VRR %s; panel %u Hz VRR %s",
           k_mode_name[m], r1, r2, m != 0 ? "yes" : "no", m == 2 ? "yes" : "no", (unsigned)g_out.hz, g_out.vrr ? "on" : "off");
}

void sw2_video_set_mode(int m)
{
    m = m < 0 || m > 2 ? 1 : m;
    g_disp = m;
    set_mode(mode_now());
}

/* The output: what VI2 reports (refresh, VRR, the buffer's maximum resolution level) and the
 * window size chosen. Docked, in this order: 1080p at 120 Hz, else 4K at 60, else 1080p at
 * 60, each with VRR where the TV has it. The app can only ask (120 Hz and VRR capable, the
 * window's size); VI2 picks the TV mode. So: a 1080p window asking for 120 Hz and VRR; if the
 * TV settles below 120 Hz and its buffer level is the highest (3: taken for 4K), a 3840x2160
 * window instead. Handheld: the panel's 1920x1080. Polled once a second; a dock or undock
 * changes the window's size and the presenter makes a new swapchain. */

static void out_size(u32 w, u32 h)
{
    if (w != g_out.w || h != g_out.h) {
        const Result r = nwindowSetDimensions(g_win, w, h);
        nc_log("sw2xbox-video", "output: window %ux%u (rc %x)", (unsigned)w, (unsigned)h, r);
        g_out.settle = 0;
        if (R_SUCCEEDED(r)) {
            g_out.w = w, g_out.h = h;
        }
    }
}

/* Between two presents. 60 Hz on a TV may have taken a 4K window; a TV's 120 Hz mode is 1080p, where such a
 * window shows only its corner, zoomed in. So a change to or from 60 Hz starts again from
 * 1080p, and out_poll takes 4K where the TV stays below 120 Hz. */
static void out_redo(void)
{
    if (g_out.redo && g_out.known && !g_keep) {
        g_out.redo = false;
        g_out.tried_4k = false;
        g_out.settle = 0;
        g_out.wait_4k = g_mode == 0 ? 3 : 10;
        out_size(1920, 1080);
        if (g_mode == 2) {          /* VRR by way of fixed 120 Hz, as at the start (out_poll) */
            set_mode(1);
            g_out.vrr_after = 3;
        }
    }
}

static void out_poll(void)
{
    const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
    Vi2Display *d = NULL;
    u32 hz = 0, level = 0;
    bool vrr = false;
    const bool ok = R_SUCCEEDED(nwindowGetVi2Display(g_win, &d)) && d &&
                    R_SUCCEEDED(vi2QueryDisplayRefreshRate(d, &hz, &vrr));
    if (ok) {
        vi2QueryDisplayBufferMaxResolution(d, &level);
    }
    if (!g_out.known || docked != g_out.docked || (ok && (hz != g_out.hz || vrr != g_out.vrr || level != g_out.level))) {
        Vi2DisplayModeCapability cap = {0};
        if (ok) {
            vi2QueryDisplayModeCapability(d, &cap);
        }
        nc_log("sw2xbox-video", "output: %s, %u Hz, VRR %s, buffer level %u, modes %llx/%llx",
               docked ? "docked" : "handheld", (unsigned)hz, vrr ? "on" : "off", (unsigned)level,
               (unsigned long long)cap.refresh_rates, (unsigned long long)cap.refresh_rates_secondary);
    }
    if (!g_out.known || docked != g_out.docked) {
        g_out.docked = docked;
        g_out.tried_4k = false;
        out_size(1920, 1080);
        if (d && !g_keep) {
            vi2SetDisplay120HzCapability(d, g_mode != 0);
            vi2SetDisplayVrrCapability(d, g_mode == 2);
        }
        g_out.known = true;
        /* VRR asked at the start left the panel at 60 Hz (VI2 picks the mode from the presents,
         * 30 or 60 a second here); after fixed 120 Hz the panel stays at 120 with VRR
         * (r88-r90: cycling round fixed it). So VRR goes by fixed 120 Hz for two seconds first. */
        if (mode_now() == 2 && !g_keep) {
            set_mode(1);
            g_out.vrr_after = 2;
        } else {
            g_out.vrr_after = 0;
            set_mode(mode_now());
        }
    }
    g_out.known = true;
    if (ok) {
        g_out.hz = hz, g_out.vrr = vrr, g_out.level = level;
    }
    if (g_out.vrr_after == 1 && g_out.wait_4k == 10 && docked && hz < 120 && g_out.settle < 8) {
        g_out.vrr_after++;          /* (60 Hz was left: the TV isn't at 120 Hz yet, VRR asked now would keep it at 60) */
    }
    if (g_out.vrr_after && --g_out.vrr_after == 0) {
        nc_log("sw2xbox-video", "output: now VRR (the panel at %u Hz)", (unsigned)g_out.hz);
        set_mode(mode_now());
    }
    g_out.settle++;
    if (docked && ok && !g_keep && g_out.w > 1920 && hz >= 120) {
        out_size(1920, 1080);       /* the TV went to 120 Hz by itself: 1080p (tried_4k stays: no going back and forth) */
    }
    if (docked && ok && !g_keep && !g_out.tried_4k && g_out.settle >= (g_out.wait_4k ? g_out.wait_4k : 3) && hz < 120 && level >= 3 && !getenv("SW2XBOX_NO4K")) {
        g_out.tried_4k = true;      /* no 120 Hz on this TV: 4K at 60 */
        nc_log("sw2xbox-video", "output: no 120 Hz docked; a 4K window");
        out_size(3840, 2160);
    }
}

void sw2_video_cycle_mode(void)
{
    sw2_video_set_mode((g_disp + 1) % 3);
}
static bool g_shown;

void sw2_window_size(const void *win, uint32_t *w, uint32_t *h)
{
    u32 ww = 0, wh = 0;
    nwindowGetDimensions((NWindow *)win, &ww, &wh);
    *w = ww ? ww : 1920;
    *h = wh ? wh : 1080;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void settings_load(void);
static bool settings_precompile(void);
static void settings_cpu_apply(void);
static void console_settings(void);
static void boot_present_start(void);

/* The window, the saved settings, the Vulkan loader and the HLE GPU's environment (replace, its caches on
 * the SD card): before the front end or, without it, as part of sw2_video_init. Once. */
static void video_open(const char *base)
{
    static bool done;
    if (done) {
        return;
    }
    done = true;
    /* (bring-up's HAKUX_HLE_PSFRAME=300 dumped frame 300's draws and texture: the Bungie-movie
     * stutter at the zoom-out, 230 + 250 ms at frame 300 in r90; set it in a request's env to use it) */
    g_win = nwindowGetDefault();
    settings_load();                    /* the saved display mode, stats, precompile */
    {   /* the display mode: SW2XBOX_DISPLAY 60 / 120 / vrr (default VRR; 120: the screen's highest
         * fixed rate, 60 on a TV); L + R + d-pad up cycles them in a run */
        const char *m = getenv("SW2XBOX_DISPLAY");
        if (!m && getenv("SW2XBOX_HZ") && atoi(getenv("SW2XBOX_HZ")) == 60) {
            m = "60";
        }
        if (!m && getenv("SW2XBOX_VRR")) {
            m = "vrr";
        }
        g_keep = m && !strcmp(m, "keep");
        nwindowSetDimensions(g_win, 1920, 1080);   /* the output (out_poll): 1080p, 4K docked on a 60 Hz TV */
        g_out.w = 1920, g_out.h = 1080;
        sw2_video_set_mode(!m ? 2 : !strcmp(m, "60") ? 0 : !strcmp(m, "120") ? 1 : 2);
    }
    nc_hle_set_vk_loader((void *)ovk_vkGetInstanceProcAddr);
    setenv("HAKUX_HLE_MODE", "replace", 0);
    setenv("HAKUX_NATIVE_BASE", base, 1);
    hle_disp_gamma_by_consumer(true);
    nc_log("sw2xbox-video", "video: OunceVK loader, presenting to the default window, caches in %s", base);
}

/* Before the title boots (its settings chosen): the console's settings, the CPU clock, the precompile. */
void sw2_video_init(const char *base)
{
    video_open(base);
    settings_cpu_apply();               /* main.c restores the startup rate when the run ends */
    console_settings();
    /* precompile: the title's recorded pipelines built before it starts (the record grows as
     * it is played: "all" is every one seen so far). HAKUX_HLE_PREBUILD=0: none. */
    extern void hle_pipe_set_options(bool async, bool prebuild);
    hle_pipe_set_options(sw2_opt_get(SW2_OPT_ASYNC_SHADERS) != 0, settings_precompile());
    if (settings_precompile()) {        /* on unless turned off (every game precompiles; only what the caches lack is compiled) */
        setenv("HAKUX_HLE_PREBUILD", "1", 0);
        boot_present_start();
    } else if (sw2_front_on()) {
        boot_present_start();           /* the front end's loading screen */
    }
}

/* The frame's half size in the window: letterboxed to the frame's shape (4:3 for SD). */
static bool g_widescreen = true;    /* settings: the console's widescreen setting (a 16:9 TV) */

/* The options the front end added (settings.json; sw2_opt_get / set below) */
static struct {
    int stats;          /* the stats' level: 1 FPS, 2 full, 3 full + graph (0: g_osd_on is off) */
    int resolution;     /* 0-3: 1x to 4x (at the start) */
    int upscale;
    int pic[SW2_OPT_COUNT];     /* the picture's (SW2_OPT_AA and from SW2_OPT_FILTER on), by option */
    int language;       /* 0-8: XC_LANGUAGE 1-9 */
    int aspect;         /* 0 automatic, 1 4:3, 2 16:9, 3 stretched */
    int async_shaders;  /* missing shaders built in the background, not on the draw (at the start) */
} g_opt = {.stats = 2, .async_shaders = 1, .pic = {[SW2_OPT_CORNER_SOFT] = 1, [SW2_OPT_PAL60] = 1}};
/* The picture's options (and the console's region and PAL60): their names in settings.json and how many choices each has. */
static const struct {
    int id, n;
    const char *key;
} k_pic[] = {
    {SW2_OPT_AA, 3, "aa"}, {SW2_OPT_FILTER, 12, "filter"}, {SW2_OPT_SCANLINES, 2, "scanlines"}, {SW2_OPT_SIGNAL, 4, "signal"},
    {SW2_OPT_BOOST, 4, "boost"}, {SW2_OPT_CURVATURE, 5, "curvature"}, {SW2_OPT_CORNERS, 6, "corners"},
    {SW2_OPT_CORNER_SOFT, 4, "corner_soft"}, {SW2_OPT_VIGNETTE, 4, "vignette"}, {SW2_OPT_VIGNETTE_SIZE, 3, "vignette_size"},
    {SW2_OPT_SCALE, 2, "scale"}, {SW2_OPT_OVERSCAN, 3, "overscan"}, {SW2_OPT_BORDER, 11, "border"}, {SW2_OPT_MOTION, 4, "motion"},
    {SW2_OPT_REGION, 4, "region"}, {SW2_OPT_PAL60, 2, "pal60"}};
#define PIC_N (sizeof(k_pic) / sizeof(k_pic[0]))

static bool motion_wanted(void)
{
    return g_opt.pic[SW2_OPT_MOTION] != 0;
}
static bool g_scripted; /* SW2XBOX_OPTS changes the settings in this run: they aren't the player's, so not saved */
static bool g_started;  /* a game runs (or boots): what can change now does */

/* The frame's place in the window. Standard definition (under 720 lines: 640x480, 720x480,
 * 720x576) is a 4:3 picture, or 16:9 anamorphic with the console set to widescreen (as a
 * 16:9 TV shows it); 720p and 1080i frames are as they are. */
int sw2_video_scale(void)
{
    extern uint32_t g_hle_rscale;       /* vk/back.c: what the game's frames are drawn at now */
    return g_hle_rscale < 1 ? 1 : (int)g_hle_rscale;
}

float sw2_video_aspect(uint32_t fw, uint32_t fh)
{
    fw /= (uint32_t)sw2_video_scale();  /* the console's own frame size */
    fh /= (uint32_t)sw2_video_scale();
    extern int nc_kernel_av_widescreen(void);
    /* 16:9 only when the title itself output it (AV_OPTION_WIDESCREEN): Halo, which has no
     * 16:9 mode, was stretched (r100) */
    extern bool sw2_mods_widescreen(void);
    /* Older XDKs never send that option: a 720-wide frame from a title that sent nothing is the
     * anamorphic 16:9 the XDK asks for with the console set to widescreen (Dead or Alive 3's 4:3
     * movies came pillarboxed inside it and showed too narrow); 640-wide ones (Halo) stay 4:3 */
    const int aw = nc_kernel_av_widescreen();
    const bool wide = (g_widescreen && (aw == 1 || (aw < 0 && fw == 720))) || sw2_mods_widescreen();
    return g_opt.aspect == 1   ? 4.0f / 3.0f            /* the player's choice (Settings: Aspect) */
           : g_opt.aspect == 2 ? 16.0f / 9.0f
           : g_opt.aspect == 3 ? 0.0f
           : fh < 720          ? (wide ? 16.0f / 9.0f : 4.0f / 3.0f)
                               : (float)fw / (float)fh;
}

static void place(uint32_t fw, uint32_t fh, uint32_t ww, uint32_t wh, float *sx, float *sy)
{
    const float wa = (float)ww / (float)wh, a = sw2_video_aspect(fw, fh), fa = a > 0.0f ? a : wa;
    *sx = *sy = 1.0f;
    if (wa > fa) {
        *sx = fa / wa;
    } else {
        *sy = wa / fa;
    }
}

/* One refresh: the front frame put up, the call paced by the swapchain; with nothing to
 * show yet (the GPU not up, no frame), a 16 ms wait instead. */
/* SW2XBOX bring-up: memory over time (r28/r29 died at frame ~758 both times). */
static PFN_vkAllocateMemory g_real_alloc;
static PFN_vkFreeMemory g_real_free;
static volatile long g_vk_allocs, g_vk_bytes;
static VKAPI_ATTR VkResult VKAPI_CALL count_alloc(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a,
                                                  VkDeviceMemory *m)
{
    const VkResult r = g_real_alloc(d, i, a, m);
    if (r == VK_SUCCESS) {
        __atomic_add_fetch(&g_vk_allocs, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_vk_bytes, (long)i->allocationSize, __ATOMIC_RELAXED);
    } else {
        nc_log("sw2xbox-video", "mem: vkAllocateMemory of %llu bytes failed: %d", (unsigned long long)i->allocationSize, r);
    }
    return r;
}
static VKAPI_ATTR void VKAPI_CALL count_free(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a)
{
    if (m) {
        __atomic_sub_fetch(&g_vk_allocs, 1, __ATOMIC_RELAXED);
    }
    g_real_free(d, m, a);
}

/* bring-up (r53): every 100 ms, where the guest CPU is: the frame's EIP and the last slow-path
 * calls (guest address, the EIP of the access), so the log holds the last moments of a crash */
struct sw2_smr { uint32_t va; uint32_t n; uint64_t host_pc; };
extern struct sw2_smr g_sw2_smr[64];
extern uint32_t g_sw2_smr_n;
extern NcCpu *g_sw2_cpu;
extern uint32_t sw2_cpu_frame_rip(void);
static void rip_ring(void)
{
    static uint64_t next;
    const uint64_t t = now_ns();
    if (t < next) {
        return;
    }
    static int trace = -1;     /* every 20 ms with env SW2XBOX_TRACE (r61, over nxlink's socket), else each second:
                                * fsync'd per line in agent runs, 50 lines a second starved the guest (r68) */
    if (trace < 0) {
        trace = getenv("SW2XBOX_TRACE") != NULL || getenv("SW2XBOX_RIPFAST") != NULL;
    }
    next = t + (trace ? 20000000ull : 1000000000ull);
    char line[700];
    int o = 0;
    const uint32_t n = __atomic_load_n(&g_sw2_smr_n, __ATOMIC_ACQUIRE);
    static uint32_t last;
    for (uint32_t i = n > 8 ? n - 8 : 0; i < n && o < (int)sizeof(line) - 60; i++) {
        const struct sw2_smr e = g_sw2_smr[i & 63];
        uint32_t eip = 0;
        /* (only when tracing: FEX reads the running block's header for it, and from this thread that block's code
         * buffer may be freed meanwhile) */
        const bool jit = trace && nc_cpu_sample_pc(g_sw2_cpu, (uintptr_t)e.host_pc, &eip);
        o += snprintf(line + o, sizeof(line) - o, " %08x@%08x%s", e.va, jit ? eip : 0, jit ? "" : "?");
    }
    extern volatile uint64_t g_sw2_apu_frames, g_sw2_apu_done;
    extern volatile uint32_t g_sw2_apu_step, g_sw2_fe_method, g_sw2_voice_last, g_sw2_voice_in, g_sw2_voice_out;
    extern uint64_t hle_back_swap_count(void);
    nc_log("rip", "eip %08x swap %llu | apu frames %llu/%llu step %u fe %05x voice %u in %u out %u | slow path +%u:%s",
           sw2_cpu_frame_rip(), (unsigned long long)hle_back_swap_count(), (unsigned long long)g_sw2_apu_frames,
           (unsigned long long)g_sw2_apu_done, g_sw2_apu_step, g_sw2_fe_method, g_sw2_voice_last, g_sw2_voice_in,
           g_sw2_voice_out, n - last, line);
    last = n;
}

static uint32_t slow_eip(uint64_t host_pc)     /* mmio.c's, on the CPU thread */
{
    return g_sw2_cpu ? nc_cpu_guest_eip_at(g_sw2_cpu, (uintptr_t)host_pc) : 0;
}

static void mem_watch(void)
{
    extern uint32_t (*g_slow_eip)(uint64_t);
    g_slow_eip = slow_eip;
    if (!g_real_alloc && g_hvk.t.vkAllocateMemory) {
        g_real_alloc = g_hvk.t.vkAllocateMemory;
        g_real_free = g_hvk.t.vkFreeMemory;
        g_hvk.t.vkAllocateMemory = count_alloc;
        g_hvk.t.vkFreeMemory = count_free;
    }
    static uint64_t next;
    const uint64_t t = now_ns();
    if (t < next) {
        return;
    }
    next = t + 2000000000ull;
    u64 used = 0, total = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    const struct mallinfo mi = mallinfo();
    nc_log("sw2xbox-video", "mem: process %llu of %llu MiB, heap in use %d MiB (arena %d MiB), vk memory objects %ld, allocated %ld MiB (frees not counted)",
           (unsigned long long)(used >> 20), (unsigned long long)(total >> 20), (int)(mi.uordblks >> 20), (int)(mi.arena >> 20),
           g_vk_allocs, g_vk_bytes >> 20);
    {   /* write tracking's slow paths (core/mmio.c) */
        extern uint64_t g_watch_loads, g_watch_retries, g_code_hits, g_vm_data_stores;
        static uint64_t l0, r0, c0, d0;
        nc_log("sw2xbox-video", "watch: %llu loads, %llu stores, %llu code pages written, %llu data stores kept code in 2 s",
               (unsigned long long)(g_watch_loads - l0), (unsigned long long)(g_watch_retries - r0),
               (unsigned long long)(g_code_hits - c0), (unsigned long long)(g_vm_data_stores - d0));
        l0 = g_watch_loads, r0 = g_watch_retries, c0 = g_code_hits, d0 = g_vm_data_stores;
        extern uint64_t g_slow_watch, g_slow_dev, g_slow_straddle, g_slow_other;
        extern struct SlowHot { uint32_t va; uint32_t n; } g_slow_hot[64];
        static uint64_t w0, v0, t0, o0;
        char hot[256] = "";
        size_t hn = 0;
        for (unsigned k = 0; k < 6; k++) {   /* the hottest device addresses (counts since the last line) */
            unsigned best = 64;
            for (unsigned i = 0; i < 64; i++) {
                if (g_slow_hot[i].n > 1000 && (best == 64 || g_slow_hot[i].n > g_slow_hot[best].n)) {
                    best = i;
                }
            }
            if (best == 64) {
                break;
            }
            hn += (size_t)snprintf(hot + hn, sizeof(hot) - hn, " %08x:%u", g_slow_hot[best].va, g_slow_hot[best].n);
            g_slow_hot[best].n = 1;
        }
        for (unsigned i = 0; i < 64; i++) {
            g_slow_hot[i].n = g_slow_hot[i].n > 1 ? 0 : g_slow_hot[i].n;
        }
        {   /* r193: the device hits' sources (host pc, the guest EIP it runs, the add and the access after it),
             * and the device accesses the slow path really made */
            extern struct SlowPc { uint64_t pc; uint32_t va, n, in[2], eip; } g_slow_pcs[128];
            extern uint64_t g_slow_dev_done, g_slow_dev_prefetch;
            static uint64_t dd0, dp0;
            char src[640] = "";
            size_t sn = 0;
            for (unsigned k = 0; k < 5; k++) {
                unsigned best = 128;
                for (unsigned i = 0; i < 128; i++) {
                    if (g_slow_pcs[i].n > 1000 && (best == 128 || g_slow_pcs[i].n > g_slow_pcs[best].n)) {
                        best = i;
                    }
                }
                if (best == 128) {
                    break;
                }
                const struct SlowPc *q = &g_slow_pcs[best];
                sn += (size_t)snprintf(src + sn, sizeof(src) - sn, " %08x@eip %08x [%08x %08x]:%u", q->va, q->eip,
                                       q->in[0], q->in[1], q->n);   /* (never read through q->pc: that code may be freed) */
                g_slow_pcs[best].n = 1;
            }
            for (unsigned i = 0; i < 128; i++) {
                g_slow_pcs[i].n = g_slow_pcs[i].n > 1 ? 0 : g_slow_pcs[i].n;
            }
            nc_log("sw2xbox-video", "slow devices: %llu accesses made, %llu prefetches skipped in 2 s; from:%s",
                   (unsigned long long)(g_slow_dev_done - dd0), (unsigned long long)(g_slow_dev_prefetch - dp0), src[0] ? src : " -");
            dd0 = g_slow_dev_done, dp0 = g_slow_dev_prefetch;
        }
        extern uint64_t g_slow_ticks, g_sw2_jit_ticks, g_sw2_jit_blocks, g_sw2_jit_found;
        extern uint64_t g_code_hits, g_code_hits_deferred;
        static uint64_t ch0, cd0;
        if (g_code_hits - ch0) {
            nc_log("sw2xbox-video", "code pages written: %llu in 2 s, %llu of them by threads other than the CPU's (done at its next block start)",
                   (unsigned long long)(g_code_hits - ch0), (unsigned long long)(g_code_hits_deferred - cd0));
        }
        ch0 = g_code_hits, cd0 = g_code_hits_deferred;
        {   /* who wrote code pages from the host (return addresses; base: nc_vm_wr's) */
            char w[512];
            size_t wn = 0;
            for (unsigned i = 0; i < 16 && g_code_writers[i].ra; i++) {
                const uint32_t c = __atomic_exchange_n(&g_code_writers[i].n, 0, __ATOMIC_RELAXED);
                if (c && wn < sizeof(w) - 48) {
                    wn += (size_t)snprintf(w + wn, sizeof(w) - wn, " %lx(pa %x):%u",
                                           (unsigned long)(g_code_writers[i].ra - (uintptr_t)nc_vm_wr),
                                           g_code_writers[i].pa, c);
                }
            }
            if (wn) {
                nc_log("sw2xbox-video", "code writers (offset from nc_vm_wr):%s", w);
            }
        }
        static uint64_t st0, jt0, jb0, jf0, sn0;
        extern uint64_t g_slow_straddle_native, g_slow_string;
        static uint64_t ss0;
        uint64_t hz;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
        const double tick_ms = 1000.0 / (double)(hz ? hz : 19200000);
        nc_log("sw2xbox-video", "slow: watched %llu, devices %llu, straddles %llu, other %llu in 2 s (%.1f ms/s in C); "
               "jit %llu blocks (%llu already translated), %.1f ms/s; hot:%s | straddles native %llu | string ops in C %llu",
               (unsigned long long)(g_slow_watch - w0), (unsigned long long)(g_slow_dev - v0),
               (unsigned long long)(g_slow_straddle - t0), (unsigned long long)(g_slow_other - o0),
               (double)(g_slow_ticks - st0) * tick_ms / 2.0, (unsigned long long)(g_sw2_jit_blocks - jb0),
               (unsigned long long)(g_sw2_jit_found - jf0), (double)(g_sw2_jit_ticks - jt0) * tick_ms / 2.0, hot, (unsigned long long)(g_slow_straddle_native - sn0), (unsigned long long)(g_slow_string - ss0));
        sn0 = g_slow_straddle_native;
        ss0 = g_slow_string;
        {   /* r186: a mass retranslation (10x a busy 2 s): which code pages were dropped just before, and by whom */
            static uint64_t jbm, drops0;
            const uint64_t jb = g_sw2_jit_blocks - jb0, drops = g_vm_code_drops - drops0;
            drops0 = g_vm_code_drops;
            if (jb > 20000 && jb > 10 * (jbm ? jbm : 1)) {
                char dl[900];
                size_t dn = 0;
                const uint64_t last = g_vm_code_drops;
                for (unsigned i = 0; i < 12 && i < last && dn < sizeof(dl) - 70; i++) {
                    const struct NcCodeDrop *d = &g_vm_code_drop_ring[(last - 1 - i) % NC_CODE_DROP_RING];
                    dn += (size_t)snprintf(dl + dn, sizeof(dl) - dn, " pa %x va %x lines %llx by %+ld;", d->pa, d->va,
                                           (unsigned long long)d->lines, (long)(d->ra - (uintptr_t)nc_vm_code_written));
                }
                nc_log("sw2xbox-video", "MASS RETRANSLATION: %llu blocks in 2 s (usual %llu), %llu code pages dropped; the last:%s",
                       (unsigned long long)jb, (unsigned long long)jbm, (unsigned long long)drops, dl);
            }
            jbm = jb < 20000 ? (jbm * 7 + jb) / 8 : jbm;   /* a slow average of ordinary windows */
        }
        {   /* each device's share: reads/writes and the time in its handlers over the 2 s */
            extern uint64_t g_sw2_dev_ticks[32], g_sw2_dev_rd[32], g_sw2_dev_wr[32];
            extern const char *nc_mmio_dev_name(unsigned i);
            static uint64_t dt0[32], dr0[32], dw0[32];
            char dl[400];
            size_t dn = 0;
            for (unsigned i = 0; i < 32 && nc_mmio_dev_name(i); i++) {
                const uint64_t r = g_sw2_dev_rd[i] - dr0[i], w = g_sw2_dev_wr[i] - dw0[i], t = g_sw2_dev_ticks[i] - dt0[i];
                if (r + w > 2000 && dn < sizeof(dl) - 60) {
                    dn += (size_t)snprintf(dl + dn, sizeof(dl) - dn, " %s r%llu w%llu %.1fms/s", nc_mmio_dev_name(i),
                                           (unsigned long long)r, (unsigned long long)w, (double)t * tick_ms / 2.0);
                }
                dr0[i] = g_sw2_dev_rd[i], dw0[i] = g_sw2_dev_wr[i], dt0[i] = g_sw2_dev_ticks[i];
            }
            extern uint64_t g_sw2_scout_calls, g_sw2_scout_ticks, g_sw2_scout_words;
            static uint64_t sc0, st0s, sw0;
            nc_log("sw2xbox-video", "devices in 2 s:%s | report scout: %llu calls, %.1f ms/s, %llu words", dl[0] ? dl : " (quiet)",
                   (unsigned long long)(g_sw2_scout_calls - sc0), (double)(g_sw2_scout_ticks - st0s) * tick_ms / 2.0,
                   (unsigned long long)(g_sw2_scout_words - sw0));
            sc0 = g_sw2_scout_calls, st0s = g_sw2_scout_ticks, sw0 = g_sw2_scout_words;
        }
        st0 = g_slow_ticks, jt0 = g_sw2_jit_ticks, jb0 = g_sw2_jit_blocks, jf0 = g_sw2_jit_found;
        w0 = g_slow_watch, v0 = g_slow_dev, t0 = g_slow_straddle, o0 = g_slow_other;
    }
}

/* Screenshots of the presented frame for FTP: shot-<s>.bmp at 15, 30 and 45 s
 * after the first frame shown (BMP, top-down, 32-bit). */
static void shot_write(unsigned sec, uint8_t *px, uint32_t w, uint32_t h)
{
    if (!px) {
        nc_log("sw2xbox-video", "shot %u s: no front frame", sec);
        return;
    }
    char path[96];
    snprintf(path, sizeof(path), "sdmc:/switch/sw2xbox/shot-%02u.bmp", sec);
    FILE *f = fopen(path, "wb");
    if (f) {
        const uint32_t img = w * h * 4;
        uint8_t hd[54] = { 'B', 'M' };
        const uint32_t v[] = { 54 + img, 0, 54, 40, w, (uint32_t)-(int32_t)h };
        memcpy(hd + 2, &v[0], 4);
        memcpy(hd + 10, &v[2], 4);
        memcpy(hd + 14, &v[3], 4);
        memcpy(hd + 18, &v[4], 4);
        memcpy(hd + 22, &v[5], 4);
        hd[26] = 1;
        hd[28] = 32;
        memcpy(hd + 34, &img, 4);
        fwrite(hd, 1, sizeof(hd), f);
        for (uint32_t i = 0; i < w * h; i++) {
            const uint8_t t = px[4 * i];
            px[4 * i] = px[4 * i + 2];
            px[4 * i + 2] = t;
        }
        fwrite(px, 1, img, f);
        fclose(f);
    }
    nc_log("sw2xbox-video", "shot %u s: %ux%u to %s", sec, w, h, path);
    g_free(px);
}
static void shot(unsigned sec)
{
    uint32_t w = 0, h = 0;
    uint8_t *px = hle_disp_read_front(&w, &h);
    shot_write(sec, px, w, h);
}

/* SW2XBOX_SHOT_BURST=S: six pictures in a row at S seconds, kept in memory and then written as
 * shot-2000..2005.bmp. The log has the guest's swap count at each: whether two were next to each other. */
static void shot_burst(uint64_t ns)
{
    extern uint64_t hle_back_swap_count(void);
    static int at = -1;
    static unsigned n;
    static struct { uint8_t *px; uint32_t w, h; uint64_t swap, end; } b[6];
    if (at < 0) {
        const char *e = getenv("SW2XBOX_SHOT_BURST");
        at = e ? atoi(e) : 0;
    }
    if (!at || n >= 6 || ns < at * 1000000000ull) {
        return;
    }
    b[n].swap = hle_back_swap_count();
    b[n].px = hle_disp_read_front(&b[n].w, &b[n].h);
    b[n].end = hle_back_swap_count();
    if (++n == 6) {
        for (unsigned i = 0; i < 6; i++) {
            nc_log("sw2xbox-video", "burst %u: swaps %llu to %llu", i, (unsigned long long)b[i].swap, (unsigned long long)b[i].end);
            shot_write(2000 + i, b[i].px, b[i].w, b[i].h);
        }
    }
}

/* Test runs: SW2XBOX_SHOTS="84,86,88" takes the shots at those seconds instead (at most 16);
 * SW2XBOX_SHOTS_SWAP="0,1,2" by the guest's swap count (shot-1000.bmp, shot-1001.bmp, ...);
 * SW2XBOX_SHOT_PENDING=N takes shot-900..902, a few frames apart, when N or more pipelines
 * are being built by the workers (their draws skipped: what a not-ready pipeline looks like). */
static void shots(void)
{
    static uint64_t first;
    static unsigned next = 10, list[16], nlist, at, pend_min, pend_n, pend_gap, swaps[16], nswap, swap_at;
    static bool read;
    if (!read) {
        read = true;
        const char *e = getenv("SW2XBOX_SHOTS");
        for (char *p = (char *)e; e && *p && nlist < 16;) {
            char *end;
            const unsigned long v = strtoul(p, &end, 10);
            if (end == p) {
                break;
            }
            list[nlist++] = (unsigned)v;
            p = *end == ',' ? end + 1 : end;
        }
        if (nlist) {
            next = list[0];
        }
        pend_min = getenv("SW2XBOX_SHOT_PENDING") ? (unsigned)atoi(getenv("SW2XBOX_SHOT_PENDING")) : 0;
        const char *w = getenv("SW2XBOX_SHOTS_SWAP");   /* "0,1,2,3": by the guest's swap: shot-1000+n */
        for (char *p = (char *)w; w && *p && nswap < 16;) {
            char *end;
            const unsigned long v = strtoul(p, &end, 10);
            if (end == p) {
                break;
            }
            swaps[nswap++] = (unsigned)v;
            p = *end == ',' ? end + 1 : end;
        }
    }
    if (!g_shown) {
        return;
    }
    if (swap_at < nswap) {   /* the picture on screen when the swap count reached it (one a call) */
        extern uint64_t hle_back_swap_count(void);
        if (hle_back_swap_count() >= swaps[swap_at]) {
            shot(1000 + swaps[swap_at++]);
        }
    }
    if (pend_min && pend_n < 3) {
        extern uint32_t hle_pipe_inflight(void);
        if (pend_gap) {
            pend_gap--;
        } else if (hle_pipe_inflight() >= pend_min) {
            shot(900 + pend_n++);
            pend_gap = 3;
        }
    }
    if (nlist ? at >= nlist : next > 125) {
        return;
    }
    const uint64_t t = now_ns();
    if (!first) {
        first = t;
    }
    shot_burst(t - first);
    if (t - first >= next * 1000000000ull) {
        shot(next);
        next = nlist ? (++at < nlist ? list[at] : 0) : next + 15;
    }
}

/* Bring-up: do clears, a render-pass clear and a blit reach memory on this GPU?
 * (r40: the presented frame read back as zeros even with magenta clears.) */
static void gpu_selftest(void)
{
#define T g_hvk.t
    const uint32_t W = 64, H = 64, SZ = W * H * 4;
    VkImage img[2] = { 0 };
    VkDeviceMemory imem[2] = { 0 }, bmem = 0;
    VkBuffer buf = 0;
    VkCommandPool pool = 0;
    VkFence fence = 0;
    VkCommandBuffer cb = 0;
    for (int i = 0; i < 2; i++) {
        VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_B8G8R8A8_UNORM, .extent = { W, H, 1 }, .mipLevels = 1, .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT };
        if (T.vkCreateImage(g_hvk.dev, &ci, NULL, &img[i]) != VK_SUCCESS) {
            nc_log("sw2xbox-video", "gpu test: vkCreateImage failed");
            return;
        }
        VkMemoryRequirements mr;
        T.vkGetImageMemoryRequirements(g_hvk.dev, img[i], &mr);
        VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
            .memoryTypeIndex = (uint32_t)hle_vk_memtype(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0) };
        if (T.vkAllocateMemory(g_hvk.dev, &ai, NULL, &imem[i]) != VK_SUCCESS ||
            T.vkBindImageMemory(g_hvk.dev, img[i], imem[i], 0) != VK_SUCCESS) {
            nc_log("sw2xbox-video", "gpu test: image memory failed");
            return;
        }
    }
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 3 * SZ,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    T.vkCreateBuffer(g_hvk.dev, &bci, NULL, &buf);
    VkMemoryRequirements br;
    T.vkGetBufferMemoryRequirements(g_hvk.dev, buf, &br);
    VkMemoryAllocateInfo bai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = br.size,
        .memoryTypeIndex = (uint32_t)hle_vk_memtype(br.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0) };
    T.vkAllocateMemory(g_hvk.dev, &bai, NULL, &bmem);
    T.vkBindBufferMemory(g_hvk.dev, buf, bmem, 0);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                    .queueFamilyIndex = g_hvk.qfam };
    T.vkCreateCommandPool(g_hvk.dev, &pci, NULL, &pool);
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    T.vkAllocateCommandBuffers(g_hvk.dev, &cai, &cb);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    T.vkCreateFence(g_hvk.dev, &fci, NULL, &fence);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    T.vkBeginCommandBuffer(cb, &bi);
    const VkImageAspectFlags C = VK_IMAGE_ASPECT_COLOR_BIT;
    VkBufferImageCopy r = { .imageSubresource = { C, 0, 0, 1 }, .imageExtent = { W, H, 1 } };
    /* 1: vkCmdClearColorImage, magenta */
    hle_img_barrier(cb, img[0], C, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue mag = { .float32 = { 1, 0, 1, 1 } };
    VkImageSubresourceRange rng = { C, 0, 1, 0, 1 };
    T.vkCmdClearColorImage(cb, img[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &mag, 1, &rng);
    hle_img_barrier(cb, img[0], C, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    r.bufferOffset = 0;
    T.vkCmdCopyImageToBuffer(cb, img[0], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &r);
    /* 2: dynamic rendering, loadOp CLEAR green */
    VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img[1],
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_B8G8R8A8_UNORM, .subresourceRange = rng };
    VkImageView view = 0;
    T.vkCreateImageView(g_hvk.dev, &vci, NULL, &view);
    hle_img_barrier(cb, img[1], C, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo att = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color = { .float32 = { 0, 1, 0, 1 } } };
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { W, H } },
        .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &att };
    T.vkCmdBeginRendering(cb, &ri);
    T.vkCmdEndRendering(cb);
    hle_img_barrier(cb, img[1], C, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    r.bufferOffset = SZ;
    T.vkCmdCopyImageToBuffer(cb, img[1], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &r);
    /* 3: blit magenta A over B */
    hle_img_barrier(cb, img[1], C, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit bl = { .srcSubresource = { C, 0, 0, 1 }, .srcOffsets = { { 0, 0, 0 }, { W, H, 1 } },
                       .dstSubresource = { C, 0, 0, 1 }, .dstOffsets = { { 0, 0, 0 }, { W, H, 1 } } };
    T.vkCmdBlitImage(cb, img[0], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img[1],
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
    hle_img_barrier(cb, img[1], C, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    r.bufferOffset = 2 * SZ;
    T.vkCmdCopyImageToBuffer(cb, img[1], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &r);
    T.vkEndCommandBuffer(cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    hle_vk_queue_lock();
    VkResult sr = T.vkQueueSubmit(g_hvk.queue, 1, &si, fence);
    hle_vk_queue_unlock();
    VkResult wr = sr == VK_SUCCESS ? T.vkWaitForFences(g_hvk.dev, 1, &fence, VK_TRUE, 2000000000ull) : sr;
    uint32_t *p = NULL;
    if (wr == VK_SUCCESS && T.vkMapMemory(g_hvk.dev, bmem, 0, 3 * SZ, 0, (void **)&p) == VK_SUCCESS) {
        const uint32_t c = (32 * W + 32);
        nc_log("sw2xbox-video", "gpu test: clear-image %08x %08x, render-clear %08x %08x, blit %08x %08x "
               "(want ffff00ff, ff00ff00, ffff00ff)", p[0], p[c], p[SZ / 4], p[SZ / 4 + c],
               p[SZ / 2], p[SZ / 2 + c]);
        T.vkUnmapMemory(g_hvk.dev, bmem);
    } else {
        nc_log("sw2xbox-video", "gpu test: submit %d wait %d", sr, wr);
    }
    T.vkDestroyFence(g_hvk.dev, fence, NULL);
    T.vkDestroyCommandPool(g_hvk.dev, pool, NULL);
    T.vkDestroyImageView(g_hvk.dev, view, NULL);
    T.vkDestroyBuffer(g_hvk.dev, buf, NULL);
    T.vkFreeMemory(g_hvk.dev, bmem, NULL);
    for (int i = 0; i < 2; i++) {
        T.vkDestroyImage(g_hvk.dev, img[i], NULL);
        T.vkFreeMemory(g_hvk.dev, imem[i], NULL);
    }
#undef T
}

/* Bring-up (vk/back.c, the render thread, after a swap's submit): rows of the
 * swap's source surface and of the display slot it went to. */
void sw2_probe_pixels(VkImage a, VkImageLayout la, uint32_t aw, uint32_t ah,
                      VkImage b, VkImageLayout lb, uint32_t bw, uint32_t bh, unsigned tag)
{
#define T g_hvk.t
    const VkImage im[2] = { a, b };
    const VkImageLayout ly[2] = { la, lb };
    const uint32_t iw[2] = { aw, bw }, ih[2] = { ah, bh };
    const uint32_t ROW = 4096 * 4;
    VkBuffer buf = 0;
    VkDeviceMemory bmem = 0;
    VkCommandPool pool = 0;
    VkFence fence = 0;
    VkCommandBuffer cb = 0;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4 * ROW,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    T.vkCreateBuffer(g_hvk.dev, &bci, NULL, &buf);
    VkMemoryRequirements br;
    T.vkGetBufferMemoryRequirements(g_hvk.dev, buf, &br);
    VkMemoryAllocateInfo bai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = br.size,
        .memoryTypeIndex = (uint32_t)hle_vk_memtype(br.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0) };
    T.vkAllocateMemory(g_hvk.dev, &bai, NULL, &bmem);
    T.vkBindBufferMemory(g_hvk.dev, buf, bmem, 0);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                    .queueFamilyIndex = g_hvk.qfam };
    T.vkCreateCommandPool(g_hvk.dev, &pci, NULL, &pool);
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    T.vkAllocateCommandBuffers(g_hvk.dev, &cai, &cb);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    T.vkCreateFence(g_hvk.dev, &fci, NULL, &fence);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    T.vkBeginCommandBuffer(cb, &bi);
    for (int i = 0; i < 2; i++) {
        hle_img_barrier(cb, im[i], VK_IMAGE_ASPECT_COLOR_BIT, ly[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        for (int r = 0; r < 2; r++) {   /* the middle row, and one 8 from the bottom */
            VkBufferImageCopy c = { .bufferOffset = (VkDeviceSize)(2 * i + r) * ROW,
                .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                .imageOffset = { 0, (int32_t)(r ? ih[i] - 8 : ih[i] / 2), 0 },
                .imageExtent = { iw[i] < 4096 ? iw[i] : 4096, 1, 1 } };
            T.vkCmdCopyImageToBuffer(cb, im[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &c);
        }
        hle_img_barrier(cb, im[i], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ly[i]);
    }
    T.vkEndCommandBuffer(cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    hle_vk_queue_lock();
    VkResult sr = T.vkQueueSubmit(g_hvk.queue, 1, &si, fence);
    hle_vk_queue_unlock();
    VkResult wr = sr == VK_SUCCESS ? T.vkWaitForFences(g_hvk.dev, 1, &fence, VK_TRUE, 2000000000ull) : sr;
    uint32_t *p = NULL;
    if (wr == VK_SUCCESS && T.vkMapMemory(g_hvk.dev, bmem, 0, 4 * ROW, 0, (void **)&p) == VK_SUCCESS) {
        for (int i = 0; i < 4; i++) {
            const uint32_t *q = p + i * (ROW / 4);
            const uint32_t w = iw[i / 2] < 4096 ? iw[i / 2] : 4096;
            unsigned nz = 0;
            for (uint32_t x = 0; x < w; x++) {
                nz += q[x] != 0;
            }
            nc_log("sw2xbox-video", "probe swap %u: %s %ux%u layout %d %s row: %u of %u nonzero, "
                   "x0 %08x x1/4 %08x x1/2 %08x x3/4 %08x", tag, i < 2 ? "source" : "slot", iw[i / 2],
                   ih[i / 2], ly[i / 2], i & 1 ? "bottom-8" : "middle", nz, w, q[0], q[w / 4], q[w / 2],
                   q[3 * w / 4]);
        }
        T.vkUnmapMemory(g_hvk.dev, bmem);
    } else {
        nc_log("sw2xbox-video", "probe swap %u: submit %d wait %d", tag, sr, wr);
    }
    T.vkDestroyFence(g_hvk.dev, fence, NULL);
    T.vkDestroyCommandPool(g_hvk.dev, pool, NULL);
    T.vkDestroyBuffer(g_hvk.dev, buf, NULL);
    T.vkFreeMemory(g_hvk.dev, bmem, NULL);
#undef T
}

/* The stats overlay (osd.c): its numbers from once a second's deltas of the counters */
extern void sw2_osd_show(const char *l1, const char *l2);
extern void sw2_osd_hide(void);
extern uint64_t sw2_kcalls(void);       /* headless/source/main.c */
static bool g_osd_on = true;
static char g_osd_l1[112], g_osd_l2[80], g_osd_l3[112], g_osd_l4[80];
static uint64_t g_present_n, g_present_ns_sum, g_present_ns_max;
/* Pacing: per new guest picture shown, the refreshes the one before was held, and the time
 * between new pictures (a ring for the 1% low). */
static uint64_t g_new_n, g_new_ns_sum, g_new_ns_max;
static unsigned g_held[4];              /* held 1, 2, 3, 4+ refreshes (this second) */
#define PACE_RING 512u
static uint32_t g_pace_ring[PACE_RING]; /* intervals, us */
static unsigned g_pace_n;

/* VRR: present when a new picture is the front one (polled each 0.5 ms: at most that late),
 * or again halfway to the next expected one when the rate is below ~50 fps (low framerate
 * compensation: the panel's VRR floor), never more often than 8 ms. */
static uint64_t g_vrr_last_present, g_vrr_last_new, g_vrr_interval = 33333333ull;
static uint32_t g_vrr_gen, g_vrr_sid;
static unsigned g_vrr_repeats;

static bool vrr_due(void)
{
    for (int spins = 0; spins < 64; spins++) {      /* back to the loop now and then (the pad, the overlay) */
        uint32_t gen = 0, sid = 0;
        const uint64_t t = now_ns();
        if (hle_disp_front(&gen, &sid) && (gen != g_vrr_gen || sid != g_vrr_sid)) {
            g_vrr_gen = gen, g_vrr_sid = sid;
            if (g_vrr_last_new) {
                const uint64_t d = t - g_vrr_last_new;
                if (d > 5000000ull && d < 200000000ull) {
                    g_vrr_interval += ((int64_t)d - (int64_t)g_vrr_interval) / 8;
                }
            }
            g_vrr_last_new = t;
            g_vrr_repeats = 0;
            g_vrr_last_present = t;
            return true;
        }
        if (g_vrr_interval > 20000000ull && g_vrr_repeats == 0 && t - g_vrr_last_new >= g_vrr_interval / 2 &&
            t - g_vrr_last_present >= 8000000ull) {
            g_vrr_repeats++;
            g_vrr_last_present = t;
            return true;
        }
        if (t - g_vrr_last_present >= 8000000ull && sw2_front_wants_frames()) {   /* the menu, a fade, a message */
            g_vrr_last_present = t;
            return true;
        }
        if (t - g_vrr_last_present > 100000000ull) {   /* nothing new for 100 ms: keep the screen fed */
            g_vrr_last_present = t;
            return true;
        }
        svcSleepThread(500000ll);
    }
    return false;
}

static double g_lat_sum;
static unsigned g_lat_n;

static void pace_frame(uint64_t t)
{
    uint32_t gen = 0, sid = 0;
    const bool front = hle_disp_front(&gen, &sid);
    static uint32_t lgen, lsid;
    static unsigned held;
    static uint64_t lnew;
    held++;
    if (!front || (gen == lgen && sid == lsid)) {
        return;
    }
    lgen = gen, lsid = sid;
    {   /* latency estimate: the flip (the vblank it came at) to the pickup, plus the pickup to
         * the screen: a refresh in the fixed modes (two images, the next vsync), ~1 ms with VRR */
        extern uint64_t nc_dev_nv2a_last_vblank_ns(void);
        const uint64_t vb = nc_dev_nv2a_last_vblank_ns();
        const double refresh = g_mode == 0 ? 16.67 : g_mode == 1 ? 8.33 : 1.0;
        if (vb && t > vb && t - vb < 100000000ull) {
            g_lat_sum += (double)(t - vb) / 1e6 + refresh;
            g_lat_n++;
        }
    }
    if (lnew) {
        const uint64_t d = t - lnew;
        g_new_n++;
        g_new_ns_sum += d;
        g_new_ns_max = d > g_new_ns_max ? d : g_new_ns_max;
        g_held[held >= 4 ? 3 : held - 1]++;
        g_pace_ring[g_pace_n++ % PACE_RING] = (uint32_t)(d / 1000);
    }
    lnew = t;
    held = 0;
}

static int u32cmp(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static bool menu_is_open(void);
static char g_note[80];
static uint64_t g_note_until;
static void osd_apply(void);

/* A line on the overlay for `seconds` (0: until replaced), shown with it off too. */
void sw2_video_note(const char *text, unsigned seconds)
{
    if (sw2_front_on()) {
        sw2_front_note(text, seconds);
        return;
    }
    snprintf(g_note, sizeof(g_note), "%s", text ? text : "");
    g_note_until = seconds ? now_ns() + (uint64_t)seconds * 1000000000ull : ~0ull;
    osd_apply();
}

static void osd_apply(void)
{
    if (sw2_front_on()) {   /* it draws the stats (sw2_video_stats_text) */
        sw2_osd_hide();
        return;
    }
    if (menu_is_open()) {
        return;             /* the menu has the overlay */
    }
    extern void sw2_osd_show4(const char *, const char *, const char *, const char *);
    if (g_note[0] && now_ns() < g_note_until) {     /* a note (recording) shows even with the overlay off */
        if (g_osd_on && g_osd_l1[0]) {
            sw2_osd_show4(g_osd_l1, g_osd_l2, g_osd_l3, g_note);
        } else {
            sw2_osd_show4(g_note, NULL, NULL, NULL);
        }
    } else if (g_osd_on && g_osd_l1[0]) {
        sw2_osd_show4(g_osd_l1, g_osd_l2, g_osd_l3, g_osd_l4);
    } else {
        sw2_osd_hide();
    }
}

void sw2_video_osd_set(bool on)
{
    g_osd_on = on;
    osd_apply();
}

bool sw2_video_osd_toggle(void)
{
    sw2_video_osd_set(!g_osd_on);
    return g_osd_on;
}

/* ---- settings and the in-game menu ----------------------------------------------------
 * sdmc:/switch/sw2xbox/settings.json (flat JSON, as SW2PS2's settings.json): "display"
 * "vrr" / "120" / "60", "stats" and "precompile" true / false. Read at the start; written
 * when the menu changes one. The menu: L + R + - opens and closes it (B closes too), the
 * d-pad up / down picks, A or left / right changes; the game gets no input while it's open. */
#define SETTINGS_PATH "sdmc:/switch/sw2xbox/settings.json"
static struct {
    bool open;
    int sel;
    bool precompile;
    bool progressive;   /* 480p, 720p and 1080i allowed (an HDTV on component) */
    bool surround;      /* Dolby Surround (matrixed into the stereo out) */
    bool ws_patches;    /* the public 16:9 patches (OgXHD's database) for the titles it has */
    bool cpu_max;       /* the CPU at its highest rate (1702 MHz) while the title runs (main.c) */
} g_menu = {.cpu_max = true, .progressive = true, .surround = false, .ws_patches = true};   /* surround: r96, Halo's DSP code for it hit an opcode the APU emulator lacks */

/* The options, by number (front.h), as the front end sees them. */
int sw2_opt_get(int id)
{
    switch (id) {
    case SW2_OPT_DISPLAY: return g_disp;
    case SW2_OPT_STATS: return g_osd_on ? g_opt.stats : 0;
    case SW2_OPT_PRECOMPILE: return g_menu.precompile;
    case SW2_OPT_WIDESCREEN: return g_widescreen;
    case SW2_OPT_PROGRESSIVE: return g_menu.progressive;
    case SW2_OPT_SURROUND: return g_menu.surround;
    case SW2_OPT_WS_PATCHES: return g_menu.ws_patches;
    case SW2_OPT_CPU_CLOCK: return g_menu.cpu_max;
    case SW2_OPT_RESOLUTION: return g_opt.resolution;
    case SW2_OPT_UPSCALE: return g_opt.upscale;
    case SW2_OPT_LANGUAGE: return g_opt.language;
    case SW2_OPT_ASPECT: return g_opt.aspect;
    case SW2_OPT_ASYNC_SHADERS: return g_opt.async_shaders;
    default: return id >= 0 && id < SW2_OPT_COUNT ? g_opt.pic[id] : 0;
    }
}

bool sw2_video_motion_ready(bool *docked)
{
    *docked = g_out.docked;
    return g_mode == 1 && g_out.hz >= 120;
}

bool sw2_video_can_120(bool wait)
{
    /* (from 60 Hz to 120 takes a TV some seconds; tried_4k, or ten polls without a change: it stays below) */
    for (int i = 0; wait && i < 120 && g_disp != 0 && g_out.hz < 120 && !g_out.tried_4k && g_out.settle < 10; i++) {
        svcSleepThread(100000000ll);
    }
    return g_mode != 0 && g_out.hz >= 120;
}

void sw2_opt_set(int id, int v)
{
    switch (id) {
    case SW2_OPT_DISPLAY:
        if (v >= 0 && v <= 2) {
            g_out.vrr_after = 0;
            sw2_video_set_mode(v);
        }
        break;
    case SW2_OPT_STATS:
        if (v > 0 && v <= 3) {
            g_opt.stats = v;
        }
        g_osd_on = v > 0;
        break;
    case SW2_OPT_PRECOMPILE: g_menu.precompile = v != 0; break;
    case SW2_OPT_WIDESCREEN: g_widescreen = v != 0; break;      /* the picture now; the console's at the next start */
    case SW2_OPT_PROGRESSIVE: g_menu.progressive = v != 0; break;
    case SW2_OPT_SURROUND: g_menu.surround = v != 0; break;
    case SW2_OPT_WS_PATCHES: g_menu.ws_patches = v != 0; break;
    case SW2_OPT_CPU_CLOCK:
        g_menu.cpu_max = v != 0;
        if (g_started) {
            extern void sw2_cpu_clock_set(bool max);
            sw2_cpu_clock_set(g_menu.cpu_max);
        }
        break;
    case SW2_OPT_RESOLUTION:
        g_opt.resolution = v < 0 || v > 3 ? 0 : v;
        if (g_started) {                /* the running game's from its next frame (vk/back.c rescale_poll) */
            extern void nc_hle_set_render_scale(int scale);
            nc_hle_set_render_scale(g_opt.resolution + 1);
        }
        break;
    case SW2_OPT_UPSCALE: g_opt.upscale = v != 0; break;
    case SW2_OPT_LANGUAGE: g_opt.language = v < 0 || v > 8 ? 0 : v; break;
    case SW2_OPT_ASPECT: g_opt.aspect = v < 0 || v > 3 ? 0 : v; break;
    case SW2_OPT_ASYNC_SHADERS: g_opt.async_shaders = v != 0; break;
    default:
        for (unsigned i = 0; i < PIC_N; i++) {
            if (k_pic[i].id == id) {
                g_opt.pic[id] = v < 0 || v >= k_pic[i].n ? 0 : v;
            }
        }
        if (id == SW2_OPT_MOTION && g_out.known && !g_out.vrr_after && g_mode != mode_now()) {
            set_mode(mode_now());
        }
        break;
    }
}

void sw2_opt_save(const int v[SW2_OPT_COUNT])
{
    static const char *const k_disp[3] = {"60", "120", "vrr"};
    if (g_scripted) {
        return;
    }
    FILE *f = fopen(SETTINGS_PATH ".new", "w");
    if (!f) {
        return;
    }
#define TF(id) (v[id] ? "true" : "false")
    fprintf(f, "{\"display\": \"%s\", \"stats\": %s, \"stats_level\": %d, \"precompile\": %s, \"widescreen\": %s, "
            "\"progressive\": %s, \"surround\": %s, \"widescreen_patches\": %s, \"cpu_clock\": \"%s\", "
            "\"resolution\": %d, \"upscale\": \"%s\", \"language\": %d, \"aspect\": %d, \"async_shaders\": %s",
            k_disp[v[SW2_OPT_DISPLAY]], TF(SW2_OPT_STATS), v[SW2_OPT_STATS] ? v[SW2_OPT_STATS] : g_opt.stats,
            TF(SW2_OPT_PRECOMPILE), TF(SW2_OPT_WIDESCREEN), TF(SW2_OPT_PROGRESSIVE), TF(SW2_OPT_SURROUND),
            TF(SW2_OPT_WS_PATCHES), v[SW2_OPT_CPU_CLOCK] ? "max" : "stock", v[SW2_OPT_RESOLUTION] + 1,
            v[SW2_OPT_UPSCALE] ? "sharp" : "smooth", v[SW2_OPT_LANGUAGE] + 1, v[SW2_OPT_ASPECT],
            TF(SW2_OPT_ASYNC_SHADERS));
#undef TF
    for (unsigned i = 0; i < PIC_N; i++) {
        fprintf(f, ", \"%s\": %d", k_pic[i].key, v[k_pic[i].id]);
    }
    fputs("}\n", f);
    fclose(f);
    remove(SETTINGS_PATH);
    rename(SETTINGS_PATH ".new", SETTINGS_PATH);
}

static void settings_save(void)
{
    int v[SW2_OPT_COUNT];
    for (int i = 0; i < SW2_OPT_COUNT; i++) {
        v[i] = sw2_opt_get(i);
    }
    sw2_opt_save(v);
}

/* the value after "key": in a flat JSON text (NULL: none) */
static const char *json_val(const char *t, const char *key)
{
    char k[40];
    snprintf(k, sizeof(k), "\"%s\"", key);
    const char *p = strstr(t, k);
    if (!p) {
        return NULL;
    }
    p = strchr(p + strlen(k), ':');
    if (!p) {
        return NULL;
    }
    for (p++; *p == ' ' || *p == '"'; p++) {
    }
    return p;
}

/* At the start (sw2_video_init): the saved settings over the defaults. */
static void settings_load(void)
{
    char t[1024] = "";
    FILE *f = fopen(SETTINGS_PATH, "r");
    if (f) {
        t[fread(t, 1, sizeof(t) - 1, f)] = 0;
        fclose(f);
    }
    const char *v;
    if ((v = json_val(t, "display")) && !getenv("SW2XBOX_DISPLAY")) {
        setenv("SW2XBOX_DISPLAY", !strncmp(v, "60", 2) ? "60" : !strncmp(v, "120", 3) ? "120" : "vrr", 1);
    }
    if ((v = json_val(t, "stats"))) {
        g_osd_on = !strncmp(v, "true", 4);
    }
    g_menu.precompile = !(v = json_val(t, "precompile")) || !strncmp(v, "true", 4);   /* on unless turned off */
    if ((v = json_val(t, "widescreen"))) {
        g_widescreen = !strncmp(v, "true", 4);
    }
    if ((v = json_val(t, "progressive"))) {
        g_menu.progressive = !strncmp(v, "true", 4);
    }
    if ((v = json_val(t, "surround"))) {
        g_menu.surround = !strncmp(v, "true", 4);
    }
    if ((v = json_val(t, "widescreen_patches"))) {
        g_menu.ws_patches = !strncmp(v, "true", 4);
    }
    if ((v = json_val(t, "cpu_clock"))) {
        g_menu.cpu_max = strncmp(v, "stock", 5) != 0;
    }
    if ((v = json_val(t, "stats_level")) && atoi(v) >= 1 && atoi(v) <= 3) {
        g_opt.stats = atoi(v);
    }
    if ((v = json_val(t, "resolution"))) {
        sw2_opt_set(SW2_OPT_RESOLUTION, atoi(v) - 1);
    }
    if ((v = json_val(t, "fxaa"))) {
        g_opt.pic[SW2_OPT_AA] = !strncmp(v, "true", 4);     /* (files from before "aa") */
    }
    if ((v = json_val(t, "upscale"))) {
        g_opt.upscale = !strncmp(v, "sharp", 5);
    }
    if ((v = json_val(t, "language"))) {
        sw2_opt_set(SW2_OPT_LANGUAGE, atoi(v) - 1);
    }
    if ((v = json_val(t, "aspect"))) {
        sw2_opt_set(SW2_OPT_ASPECT, atoi(v));
    }
    for (unsigned i = 0; i < PIC_N; i++) {
        if ((v = json_val(t, k_pic[i].key))) {
            sw2_opt_set(k_pic[i].id, atoi(v));
        }
    }
    if ((v = json_val(t, "async_shaders"))) {
        g_opt.async_shaders = !strncmp(v, "true", 4);
    }
    if (getenv("SW2XBOX_ASYNC_SHADERS")) {
        g_opt.async_shaders = atoi(getenv("SW2XBOX_ASYNC_SHADERS")) != 0;
    }
    if (getenv("SW2XBOX_CPU")) {
        g_menu.cpu_max = strcmp(getenv("SW2XBOX_CPU"), "stock") != 0;
    }
    if (getenv("SW2XBOX_WSPATCH")) {
        g_menu.ws_patches = atoi(getenv("SW2XBOX_WSPATCH")) != 0;
    }
    if (getenv("SW2XBOX_SURROUND")) {
        g_menu.surround = atoi(getenv("SW2XBOX_SURROUND")) != 0;
    }
    if (getenv("SW2XBOX_RES")) {        /* 1-4 */
        sw2_opt_set(SW2_OPT_RESOLUTION, atoi(getenv("SW2XBOX_RES")) - 1);
    }
    if (getenv("SW2XBOX_REGION")) {     /* 0-3, as SW2_OPT_REGION; a run with it or PAL60 saves no settings */
        g_scripted = true;
        sw2_opt_set(SW2_OPT_REGION, atoi(getenv("SW2XBOX_REGION")));
    }
    if (getenv("SW2XBOX_PAL60")) {
        g_scripted = true;
        sw2_opt_set(SW2_OPT_PAL60, atoi(getenv("SW2XBOX_PAL60")) != 0);
    }
    if (getenv("SW2XBOX_PRECOMPILE")) {
        g_menu.precompile = atoi(getenv("SW2XBOX_PRECOMPILE")) != 0;
    }
    nc_log("sw2xbox-video", "settings: %s", t[0] ? t : "(none saved: defaults)");
}

/* The menu without the front end (it could not start, or SW2XBOX_NOFRONT). Its rows: the settings, the
 * title's mods (mods_sw2.c), Close. */
#define MENU_FIXED 8        /* the settings' rows */
static int menu_rows(void)
{
    return MENU_FIXED + (int)sw2_mods_count() + 1;
}

static void menu_draw(void)
{
    extern void sw2_osd_lines(const char *const *l, int n, int hi);
    static char l[19][64];
    const char *p[19];
    int n = 0, hi = 0;
    snprintf(l[n++], 64, "SW2XBOX settings   (L+R+- or B: close)");
    snprintf(l[n++], 64, "Display: %s", g_mode == 2 ? "VRR (up to 120 Hz)" : g_mode == 1 ? "120 Hz" : "60 Hz");
    snprintf(l[n++], 64, "Stats overlay: %s", g_osd_on ? "On" : "Off");
    snprintf(l[n++], 64, "Precompile shaders at start: %s", g_menu.precompile ? "On" : "Off");
    snprintf(l[n++], 64, "Widescreen (games with 16:9): %s", g_widescreen ? "On" : "Off");
    snprintf(l[n++], 64, "480p / 720p / 1080i: %s", g_menu.progressive ? "On" : "Off");
    snprintf(l[n++], 64, "Dolby Surround (experimental): %s", g_menu.surround ? "On" : "Off");
    snprintf(l[n++], 64, "Widescreen patches (public, 16:9): %s", g_menu.ws_patches ? "On" : "Off");
    snprintf(l[n++], 64, "CPU clock: %s", g_menu.cpu_max ? "Maximum (1702 MHz)" : "Stock");
    const unsigned nm = sw2_mods_count();
    for (unsigned i = 0; i < nm && n < 15; i++) {
        snprintf(l[n++], 64, "Mod: %.40s: %s", sw2_mods_name(i), sw2_mods_on(i) ? "On" : "Off");
    }
    snprintf(l[n++], 64, "  (all but display, stats, 16:9: at the next start)");
    snprintf(l[n++], 64, "Close");
    const int row = g_menu.sel;            /* rows: 1.. settings and mods, then Close after the note */
    hi = row < MENU_FIXED + (int)nm ? 1 + row : n - 1;
    for (int i = 0; i < n; i++) {
        p[i] = l[i];
    }
    sw2_osd_lines(p, n, hi);
}

/* Each loop of the run (main.c): true while the menu is open (the game then gets no input). */
bool sw2_video_menu(PadState *pad)
{
    const u64 held = padGetButtons(pad), down = padGetButtonsDown(pad);
    const u64 combo = HidNpadButton_L | HidNpadButton_R | HidNpadButton_Minus;
    static bool combo_was;
    const bool combo_now = (held & combo) == combo;
    const bool toggle = combo_now && !combo_was;
    combo_was = combo_now;
    if (!g_menu.open) {
        if (toggle) {
            g_menu.open = true;
            g_menu.sel = 0;
            nc_log("sw2xbox-video", "menu: open");
            menu_draw();
        }
        return g_menu.open;
    }
    bool changed = false;
    if (toggle || (down & HidNpadButton_B) || (g_menu.sel == menu_rows() - 1 && (down & HidNpadButton_A))) {
        g_menu.open = false;
        nc_log("sw2xbox-video", "menu: closed");
        osd_apply();
        return true;            /* this loop's buttons are the menu's still */
    }
    if (down & HidNpadButton_Down) {
        g_menu.sel = (g_menu.sel + 1) % menu_rows();
    }
    if (down & HidNpadButton_Up) {
        g_menu.sel = (g_menu.sel + menu_rows() - 1) % menu_rows();
    }
    const bool fwd = down & (HidNpadButton_A | HidNpadButton_Right), back = down & HidNpadButton_Left;
    if (fwd || back) {
        if (g_menu.sel == 0) {
            sw2_video_set_mode((g_mode + (fwd ? 2 : 1)) % 3);   /* VRR, 120, 60 order: down the list */
            changed = true;
        } else if (g_menu.sel == 1) {
            g_osd_on = !g_osd_on;
            changed = true;
        } else if (g_menu.sel == 2) {
            g_menu.precompile = !g_menu.precompile;
            changed = true;
        } else if (g_menu.sel == 3) {
            g_widescreen = !g_widescreen;      /* the picture now; the game's own setting at the next start */
            changed = true;
        } else if (g_menu.sel == 4) {
            g_menu.progressive = !g_menu.progressive;
            changed = true;
        } else if (g_menu.sel == 5) {
            g_menu.surround = !g_menu.surround;
            changed = true;
        } else if (g_menu.sel == 6) {
            g_menu.ws_patches = !g_menu.ws_patches;
            changed = true;
        } else if (g_menu.sel == 7) {
            extern void sw2_cpu_clock_set(bool max);
            g_menu.cpu_max = !g_menu.cpu_max;   /* now */
            sw2_cpu_clock_set(g_menu.cpu_max);
            changed = true;
        } else if (g_menu.sel >= MENU_FIXED && g_menu.sel < menu_rows() - 1) {
            sw2_mods_toggle((unsigned)(g_menu.sel - MENU_FIXED));    /* its own file (enabled.txt) */
        }
    }
    if (changed) {
        settings_save();
    }
    menu_draw();
    return true;
}

static bool menu_is_open(void)
{
    return g_menu.open;
}

static void console_settings(void)
{
    /* the console's settings, as its dashboard keeps them, for every title: widescreen,
     * 480p/720p/1080i on an HDTV pack (component), Dolby Surround (matrixed: the APU's out
     * is stereo, it has no AC3/DTS encoder path here) */
    extern void nc_kernel_set_video(int64_t flags, int av_pack);
    extern void nc_kernel_set_audio(int64_t flags);
    const uint32_t vf = (g_widescreen ? 0x00010000u : 0) |
                        (g_menu.progressive ? 0x00020000u | 0x00040000u | 0x00080000u : 0) |
                        (g_opt.pic[SW2_OPT_PAL60] ? 0x00400000u : 0);    /* (a PAL console's; an NTSC one has 60 Hz anyway) */
    extern void nc_kernel_set_region(int region);
    static const int k_region[4] = {0, 1, 2, 4};
    nc_kernel_set_region(k_region[g_opt.pic[SW2_OPT_REGION] & 3]);
    nc_kernel_set_video(vf, 0 /* NC_AV_PACK_HDTV */);
    nc_kernel_set_audio(g_menu.surround ? 2 : 0);
    extern void nc_kernel_set_language(int language);
    extern void nc_hle_set_render_scale(int scale);
    nc_kernel_set_language(g_opt.language + 1);
    nc_hle_set_render_scale(g_opt.resolution + 1);
    g_started = true;
    extern void sw2_mods_set_db(bool on);
    sw2_mods_set_db(g_menu.ws_patches);
    nc_log("sw2xbox-video", "console settings: video flags %08x (HDTV pack), audio flags %u, language %d, resolution %dx, region %d (0 the game's, 1 NA, 2 Japan, 3 Europe)", vf,
           g_menu.surround ? 2u : 0u, g_opt.language + 1, g_opt.resolution + 1, g_opt.pic[SW2_OPT_REGION]);
}

static void settings_cpu_apply(void)
{
    extern void sw2_cpu_clock_set(bool max);
    sw2_cpu_clock_set(g_menu.cpu_max);
}

static bool settings_precompile(void)
{
    return g_menu.precompile;
}

/* The numbers behind the stats, once a second (osd_tick) */
static struct {
    bool known;
    double fps, made, guest, presents, avg, low, max, lat, jit, kcalls;
    uint64_t pipes;
} g_st;

/* Each refresh: the counters' deltas once a second (also the first to give the overlay its text). */
static void osd_tick(void)
{
    extern volatile uint64_t g_sw2_apu_frames;
    extern int64_t hle_host_vblank_period_ns(void);     /* (20 ms in PAL's 50 Hz modes) */
    extern uint64_t hle_back_swap_count(void);
    static uint64_t t0, presents0, swaps0, kcalls0, apu0, news0, vbl0;
    static unsigned g_pace_log;
    static uint32_t slow0;
    const uint64_t t = now_ns();
    if (!t0) {
        t0 = t;
        return;
    }
    if (t - t0 < 1000000000ull) {
        return;
    }
    const double s = (double)(t - t0) / 1e9;
    const uint64_t swaps = hle_back_swap_count(), kcalls = sw2_kcalls(), apu = g_sw2_apu_frames;
    const uint32_t slow = __atomic_load_n(&g_sw2_smr_n, __ATOMIC_RELAXED);
    out_poll();
    const double hz = (double)(g_present_n - presents0) / s, gps = (double)(swaps - swaps0) / s;
    const double fps = (double)(g_new_n - news0) / s;
    const double vbl = (double)(hle_host_vblank_count() - vbl0) / s;
    const double avg = g_new_n > news0 ? (double)g_new_ns_sum / 1e6 / (double)(g_new_n - news0) : 0.0;
    double low = 0.0;               /* 1% low: the 99th percentile interval of the last 512 as fps */
    {
        const unsigned n = g_pace_n < PACE_RING ? g_pace_n : PACE_RING;
        static uint32_t tmp[PACE_RING];
        if (n >= 20) {
            memcpy(tmp, g_pace_ring, n * sizeof(tmp[0]));
            qsort(tmp, n, sizeof(tmp[0]), u32cmp);
            const uint32_t p99 = tmp[(n * 99) / 100 < n ? (n * 99) / 100 : n - 1];
            low = p99 ? 1e6 / (double)p99 : 0.0;
        }
    }
    static unsigned made0;
    const unsigned made = sw2_picture_made();
    g_st.made = (double)(made - made0) / s;
    made0 = made;
    g_st.fps = fps, g_st.guest = gps, g_st.presents = hz, g_st.avg = avg, g_st.low = low, g_st.max = (double)g_new_ns_max / 1e6;
    g_st.lat = g_lat_n ? g_lat_sum / g_lat_n : 0.0;
    snprintf(g_osd_l1, sizeof(g_osd_l1), "FPS %.1f | guest %.2f | speed %.0f%% | presents %.0f/s | made %.0f/s | vbl %.1f", fps, gps,
             gps / (hle_host_vblank_period_ns() >= 18000000 ? 25.0 : 30.0) * 100.0, hz, g_st.made, vbl);
    snprintf(g_osd_l2, sizeof(g_osd_l2), "frame %.1f max %.1f | 1%% low %.1f | held 1:%u 2:%u 3:%u 4+:%u", avg,
             (double)g_new_ns_max / 1e6, low, g_held[0], g_held[1], g_held[2], g_held[3]);
    extern volatile uint32_t g_sw2_cpu_mhz;
    extern volatile int32_t g_sw2_soc_dc;
    char soc[16] = "--";
    if (g_sw2_soc_dc > -1000) {
        snprintf(soc, sizeof(soc), "%.1fC", g_sw2_soc_dc / 10.0);
    }
    snprintf(g_osd_l3, sizeof(g_osd_l3), "%s | %ux%u %uHz%s %s | lat %.1f | CPU %u %s", k_mode_name[g_mode],
             (unsigned)g_out.w, (unsigned)g_out.h, (unsigned)g_out.hz, g_out.vrr ? " VRR" : "",
             g_out.docked ? "TV" : "handheld", g_lat_n ? g_lat_sum / g_lat_n : 0.0, (unsigned)g_sw2_cpu_mhz, soc);
    {
        extern void hle_draw_pipe_counts(uint64_t *, uint64_t *, uint64_t *);
        extern void hle_pipe_progress(uint32_t *, uint32_t *);
        extern volatile uint64_t g_sw2_compiles;
        static uint64_t jit0;
        uint64_t pc = 0, pb = 0, pu = 0;
        uint32_t done = 0, total = 0;
        hle_draw_pipe_counts(&pc, &pb, &pu);
        hle_pipe_progress(&done, &total);
        const uint64_t jit = g_sw2_compiles;
        static unsigned toast = 10;      /* seconds the precompile's result is shown */
        if (!total && g_sw2_prebuild_ok && toast && g_shown) {
            toast--;
            if (g_sw2_prebuild_ok == 0xffffffffu) {
                snprintf(g_osd_l4, sizeof(g_osd_l4), "Precompile: no shaders built (%u ms)", (unsigned)g_sw2_prebuild_ms);
            } else {
                snprintf(g_osd_l4, sizeof(g_osd_l4), "Precompiled %u shaders in %.1f s", (unsigned)g_sw2_prebuild_ok,
                         g_sw2_prebuild_ms / 1000.0);
            }
        } else if (total) {
            char bar[21];
            const unsigned f = (unsigned)(20ull * done / total);
            for (unsigned i = 0; i < 20; i++) {
                bar[i] = i < f ? '#' : '.';
            }
            bar[20] = 0;
            snprintf(g_osd_l4, sizeof(g_osd_l4), "precompiling [%s] %u/%u", bar, done, total);
        } else {
            snprintf(g_osd_l4, sizeof(g_osd_l4), "pipes new %llu rec %llu/%llu | jit %llu/s | kc %llu sl %u",
                     (unsigned long long)pc, (unsigned long long)pu, (unsigned long long)pb,
                     (unsigned long long)((double)(jit - jit0) / s),
                     (unsigned long long)((double)(kcalls - kcalls0) / s), (unsigned)((double)(slow - slow0) / s));
        }
        (void)apu, (void)apu0;
        g_st.pipes = pc, g_st.jit = (double)(jit - jit0) / s, g_st.kcalls = (double)(kcalls - kcalls0) / s;
        g_st.known = true;
        jit0 = jit;
    }
    g_lat_sum = 0.0, g_lat_n = 0;
    if (g_pace_log == 3) {             /* the screen's mode as VI2 reports it */
        Vi2Display *d = NULL;
        u32 dhz = 0;
        bool dvrr = false;
        if (R_SUCCEEDED(nwindowGetVi2Display(g_win, &d)) && d && R_SUCCEEDED(vi2QueryDisplayRefreshRate(d, &dhz, &dvrr))) {
            nc_log("sw2xbox-video", "pace: display %u Hz, VRR %s", (unsigned)dhz, dvrr ? "on" : "off");
        } else {
            nc_log("sw2xbox-video", "pace: display mode unknown");
        }
    }
    if (++g_pace_log % 5 == 0) {
        nc_log("sw2xbox-video", "pace: %s | %s | %s | %s", g_osd_l1, g_osd_l2, g_osd_l3, g_osd_l4);
    }
    news0 = g_new_n, vbl0 = hle_host_vblank_count();
    g_new_ns_sum = g_new_ns_max = 0;
    memset(g_held, 0, sizeof(g_held));
    presents0 = g_present_n, swaps0 = swaps, kcalls0 = kcalls, apu0 = apu, slow0 = slow;
    g_present_ns_sum = g_present_ns_max = 0;
    t0 = t;
    osd_apply();
}

void sw2_video_wait_screen_bar(const char *l1, const char *l2, unsigned done, unsigned total);
void sw2_video_wait_screen_off(void);

/* ---- the front end (ui/source/front.h): what it takes from here ----------------------- */

void sw2_video_stats_text(int level, char *out, size_t len)
{
    extern volatile uint32_t g_sw2_cpu_mhz;
    extern volatile int32_t g_sw2_soc_dc;
    out[0] = 0;
    if (!g_st.known) {
        return;
    }
    char made[24] = "";
    if (g_st.made >= 1) {           /* framegen: the game's pictures, and all of them */
        snprintf(made, sizeof(made), " > %.0f", g_st.fps + g_st.made);
    }
    if (level == 1) {
        snprintf(out, len, "%.0f%s FPS", g_st.fps, made);
        return;
    }
    char soc[24] = "";
    if (g_sw2_soc_dc > -1000) {
        snprintf(soc, sizeof(soc), "  %.0f C", g_sw2_soc_dc / 10.0);
    }
    snprintf(out, len,
             "%.1f%s FPS  1%% low %.1f\n"
             "Frame %.1f ms  longest %.1f ms\n"
             "Game %.1f/s  screen %.0f/s  delay %.0f ms\n"
             "%s  %ux%u  %u Hz  %s\n"
             "CPU %u MHz%s\n"
             "New shaders %llu  new code %.0f/s",
             g_st.fps, made, g_st.low, g_st.avg, g_st.max, g_st.guest, g_st.presents, g_st.lat, k_mode_name[g_mode],
             (unsigned)g_out.w, (unsigned)g_out.h, (unsigned)g_out.hz, g_out.docked ? "TV" : "handheld",
             (unsigned)g_sw2_cpu_mhz, soc, (unsigned long long)g_st.pipes, g_st.jit);
}

int sw2_video_frame_times(unsigned *seq, float *out, int max)
{
    int n = 0;
    if (g_pace_n - *seq > PACE_RING) {      /* (further back than what is kept) */
        *seq = g_pace_n - PACE_RING;
    }
    while (*seq != g_pace_n && n < max) {
        out[n++] = (float)g_pace_ring[(*seq)++ % PACE_RING] / 1000.0f;
    }
    return n;
}

void sw2_video_precompile(uint32_t *done, uint32_t *total)
{
    extern void hle_pipe_progress(uint32_t *, uint32_t *);
    hle_pipe_progress(done, total);
}

bool sw2_video_ui_target(uint32_t *w, uint32_t *h, bool *can_copy)
{
    sw2_window_size(g_win, w, h);
    *can_copy = hle_present_can_copy();
    return g_hvk.dev != VK_NULL_HANDLE;
}

/* One present of the front end alone: the list, or a game's loading screen. */
void sw2_video_ui_present(void)
{
    static uint64_t polled;
    const uint64_t t = now_ns();
    if (t - polled >= 1000000000ull) {      /* the output: docked or not, its rate */
        polled = t;
        out_poll();
    }
    uint32_t ww = 0, wh = 0;
    if (hle_present_begin((struct ANativeWindow *)g_win, &ww, &wh)) {
        hle_present_end(1.0f, 1.0f, false, HLE_UPSCALE_BILINEAR, true, 0);
    } else {
        svcSleepThread(16000000ll);
    }
    out_redo();         /* (after it: the list was drawn for this size) */
}

/* The front end's own device table: hakuX's (g_hvk.t) records its draws for its batches. */
static struct VolkDeviceTable g_ui_table;
bool sw2_video_ui_host(Sw2UiHost *host)
{
    if (g_hvk.dev == VK_NULL_HANDLE) {
        return false;
    }
    volkLoadDeviceTable(&g_ui_table, g_hvk.dev);
    hle_compat_install(&g_ui_table);
    host->phys = g_hvk.phys;
    host->dev = g_hvk.dev;
    host->t = &g_ui_table;
    host->anisotropy = g_hvk.caps.aniso;
    return true;
}

static void ui_record(const HlePresentTarget *t)
{
    sw2_front_record(t->cb, t->image, t->view, t->format, t->w, t->h);
}

static bool ui_picture(const HlePresentPicture *p)
{
    const Sw2Picture q = {p->out.cb, p->out.image, p->out.view, p->out.format, p->out.w, p->out.h,
                          p->frame, p->fw, p->fh, p->serial, p->ramp, p->ramp_gen, p->slot, p->strobe};
    return sw2_picture_record(&q);
}

/* The front end up, on the HLE GPU's device (made here; the title's boot finds it made). self: this
 * NRO's path. false: without it (the old chooser and menu). */
bool sw2_video_front_open(const char *self)
{
    extern void hle_vk_set_present_early(bool on);
    video_open(APP_DIR_VIDEO "/hle");
    const int r = hle_vk_init();
    if (r) {
        nc_log("sw2xbox-video", "front end: no Vulkan device (%d)", r);
        return false;
    }
    hle_disp_setup();
    hle_vk_set_present_early(true);
    if (!sw2_front_open(self)) {
        hle_vk_set_present_early(false);
        return false;
    }
    hle_present_set_overlay(ui_record);
    hle_present_set_picture(ui_picture);
    osd_apply();
    return true;
}

/* A game was chosen: its loading screen from here, on a thread of its own, until its first frames. */
void sw2_video_front_loading(void)
{
    if (sw2_front_on()) {
        boot_present_start();
    }
}

static unsigned g_boot_presents;

/* The precompile's progress through the presenter (before the game: no frame), one refresh;
 * false when it's not the time. The precompile runs on the main thread (run_title, before the
 * frame loop), so a thread of its own calls this then; the frame loop's first pass stops it. */
static bool boot_present_once(uint32_t done, uint32_t total)
{
    extern bool hle_vk_present_early(void);
    if (g_shown || hle_vk_ready() || !hle_vk_present_early() || !total || getenv("SW2XBOX_NOBOOTPROGRESS")) {
        return false;
    }
    {
            /* the precompile: the presenter's up before the game, with no frame: its progress
             * through the overlay (one owner of the window: Vulkan's) */
            static bool logged;
            char l2[64], l3[64];
            snprintf(l2, sizeof(l2), "Precompiling shaders: %u of %u", (unsigned)done, (unsigned)total);
            unsigned n = (unsigned)(40ull * done / total);
            l3[0] = '[';
            for (unsigned i = 0; i < 40; i++) {
                l3[1 + i] = i < n ? '#' : '.';
            }
            l3[41] = ']';
            l3[42] = 0;
            const char *l[3] = { "SW2XBOX: starting the game", l2, l3 };
            extern void sw2_osd_lines(const char *const *, int, int);
            sw2_osd_lines(l, 3, -1);
            uint32_t ww = 0, wh = 0;
            if (hle_present_begin((struct ANativeWindow *)g_win, &ww, &wh)) {
                hle_present_end(1.0f, 1.0f, false, HLE_UPSCALE_BILINEAR, true, 0);
                g_boot_presents++;
                if (!logged) {
                    logged = true;
                    nc_log("sw2xbox-video", "boot screen: precompile progress through the presenter (%ux%u)", ww, wh);
                }
            } else {
                svcSleepThread(16000000ll);
            }
            return true;
        }
}

static Thread g_bp_th;
static volatile bool g_bp_stop, g_bp_on;

static void boot_present_thread(void *arg)
{
    (void)arg;
    extern void hle_pipe_progress(uint32_t *, uint32_t *);
    while (!g_bp_stop && sw2_front_on()) {
        sw2_front_loading_frame();
    }
    while (!g_bp_stop) {
        uint32_t done = 0, total = 0;
        hle_pipe_progress(&done, &total);
        if (!boot_present_once(done, total)) {
            svcSleepThread(20000000ll);
        }
    }
}

static void boot_present_start(void)
{
    if (g_bp_on) {
        return;
    }
    g_bp_stop = false;
    if (R_SUCCEEDED(threadCreate(&g_bp_th, boot_present_thread, NULL, NULL, 1u << 20, 0x2C, 2))) {
        g_bp_on = R_SUCCEEDED(threadStart(&g_bp_th));
        if (!g_bp_on) {
            threadClose(&g_bp_th);
        }
    }
}

static void boot_present_stop(void)
{
    if (g_bp_on) {
        g_bp_stop = true;
        threadWaitForExit(&g_bp_th);
        threadClose(&g_bp_th);
        g_bp_on = false;
    }
}


/* SW2XBOX_OPTS="20:motion=2,40:motion=0,60:resolution=1": picture settings changed at these seconds after the game's
 * first picture, in that order, for runs measured with nobody there. Nothing is saved from then on. */
static void opts_script(void)
{
    static const char *p;
    static uint64_t t0;
    if (!g_shown || (t0 && !p)) {
        return;
    }
    if (!t0) {
        t0 = now_ns();
        p = getenv("SW2XBOX_OPTS");
        if (!p) {
            return;
        }
        g_scripted = true;
    }
    double at = 0;
    char name[24] = "";
    int v = 0, used = 0;
    if (sscanf(p, "%lf:%23[a-z_]=%d%n", &at, name, &v, &used) != 3) {
        nc_log("sw2xbox-video", "script: not understood: %s", p);
        p = NULL;
        return;
    }
    if ((double)(now_ns() - t0) / 1e9 < at) {
        return;
    }
    int id = !strcmp(name, "resolution") ? SW2_OPT_RESOLUTION : !strcmp(name, "stats") ? SW2_OPT_STATS :
             !strcmp(name, "display") ? SW2_OPT_DISPLAY : -1;
    for (unsigned i = 0; i < PIC_N; i++) {
        if (!strcmp(name, k_pic[i].key)) {
            id = k_pic[i].id;
        }
    }
    nc_log("sw2xbox-video", "script: %s %d%s", name, v, id < 0 ? " (no such setting)" : "");
    if (id >= 0) {
        sw2_opt_set(id, v);
    }
    p += used;
    p = *p == ',' ? p + 1 : NULL;
}

void sw2_video_frame(void)
{
    boot_present_stop();                /* the frame loop has the presenter from here */
    {   /* the precompile (before the presenter is up): a boot screen with its progress */
        extern void hle_pipe_progress(uint32_t *, uint32_t *);
        static bool boot_screen;
        uint32_t done = 0, total = 0;
        hle_pipe_progress(&done, &total);
        /* from the start (main.c's "Starting" screen) until the presenter is up: the boot
         * screen, with the precompile's progress while it runs */
        extern bool hle_vk_present_early(void);
        if (!sw2_front_on() && boot_present_once(done, total)) {
            boot_screen = true;
            return;
        }
        if (!g_shown && !hle_vk_ready()) {
            boot_screen = true;
            if (sw2_front_on()) {
                sw2_front_loading_frame();
                return;
            }
            svcSleepThread(16000000ll);
            return;
        }
        extern bool sw2_video_wait_screen_is_on(void);
        if (boot_screen || sw2_video_wait_screen_is_on()) {   /* before Vulkan takes the window */
            boot_screen = false;
            sw2_video_wait_screen_off();
            osd_apply();                /* the overlay as set (the boot screen had it) */
            nc_log("sw2xbox-video", "boot screen: done after %u presents, the game's frames from here", g_boot_presents);
        }
    }
    osd_tick();
    {
        static bool tested;
        if (!tested && hle_vk_ready()) {
            tested = true;
            gpu_selftest();
        }
    }
    {   /* r37: the decoder's and the render thread's steps from 61 s after
         * the process start (the crash came at 63.7-64.7 s every time) */
        extern volatile int g_sw2_trace;
        static uint64_t t0;
        if (!t0) {
            t0 = now_ns();
        }
        /* r51: from swap 455, just before the movie ends (r47/r50 crashed at swap ~470); it slows the guest 10x */
        extern uint64_t hle_back_swap_count(void);
        if (!g_sw2_trace && getenv("SW2XBOX_TRACE") && hle_back_swap_count() >= 460) {   /* r54: over nxlink's socket (log.c), not fsync'd */
            g_sw2_trace = 1;
            nc_log("sw2xbox-video", "video: trace on (decoder methods, render-thread ops)");
        }
    }
    mem_watch();
    rip_ring();
    shots();
    opts_script();
    const uint64_t key = 0;
    static int skip = -1;               /* SW2XBOX_SKIP_UNCHANGED: the old way (an unchanged picture not presented) */
    if (skip < 0) {
        skip = getenv("SW2XBOX_SKIP_UNCHANGED") != NULL;
    }
    if (skip && hle_present_unchanged((struct ANativeWindow *)g_win, key)) {
        nc_dev_nv2a_display_pickup(now_ns());
        svcSleepThread(8000000ll);
        return;
    }
    if (g_mode == 2 && !vrr_due()) {
        return;
    }
    out_redo();
    sw2_front_frame();
    uint32_t ww = 0, wh = 0, fw = 0, fh = 0;
    static unsigned calls;
    if (calls++ == 0) {
        nc_log("sw2xbox-video", "video: first present attempt (Vulkan ready: %s)", hle_vk_ready() ? "yes" : "no");
    }
    hle_present_ahead(motion_wanted() && g_started && g_mode == 1 && !getenv("SW2XBOX_NOAHEAD"));
    {   /* black frame insertion: the presenter alternates, however late the game's pictures are */
        bool docked = false;
        const bool bfi = g_opt.pic[SW2_OPT_MOTION] == 1 && sw2_video_motion_ready(&docked) && sw2_front_playing();
        hle_present_strobe(!bfi ? 0 : docked ? 1 : 2);
    }
    if (!hle_present_begin((struct ANativeWindow *)g_win, &ww, &wh)) {
        svcSleepThread(16000000ll);
        return;
    }
    static bool began;
    if (!began) {
        began = true;
        nc_log("sw2xbox-video", "video: first swapchain image, window %ux%u", ww, wh);
    }
    {   /* every refresh presented: the acquire waits for the vsync that frees an image, so
         * its return is the panel's vsync (as Android's Choreographer gives it): the emulated
         * vblank locks to it, half a refresh from here, where the picture is picked up */
        const uint64_t t = now_ns();
        const int64_t age = hle_present_vsync_age();
        if (!skip && g_mode != 2 && age >= 0) {
            nc_dev_nv2a_display_vsync(t - (uint64_t)age);
        }
        nc_dev_nv2a_display_pickup(t);
        pace_frame(t);
    }
    float sx = 1.0f, sy = 1.0f;
    if (hle_present_frame(&fw, &fh)) {
        place(fw, fh, ww, wh, &sx, &sy);
        static unsigned frames;
        extern volatile int g_sw2_trace;
        (void)++frames;
        if (!g_shown) {
            g_shown = true;
            nc_log("sw2xbox-video", "video: first frame shown, %ux%u in a %ux%u window", fw, fh, ww, wh);
            /* the frame rates asked before the window's layer opened went by 60 Hz (the
             * layer's rate before VI2's refresh event): asked again now it's open */
            set_mode(g_mode);
            sw2_front_game_shown();
        }
    }
    hle_present_end(sx, sy, g_opt.pic[SW2_OPT_AA] == 1, g_opt.upscale ? HLE_UPSCALE_SGSR : HLE_UPSCALE_BILINEAR, true, key);
    {   /* the host's present-to-present time, for the overlay */
        static uint64_t last;
        const uint64_t t = now_ns();
        if (last) {
            g_present_n++;
            g_present_ns_sum += t - last;
            if (t - last > g_present_ns_max) {
                g_present_ns_max = t - last;
            }
        }
        last = t;
    }
}

/* After the device threads have ended (none in the driver any more): the GPU idle, then
 * the device destroyed. */
void sw2_video_exit(void)
{
    boot_present_stop();        /* (a boot that failed: still on its loading screen) */
    extern void hle_present_shutdown(void);
    if (g_hvk.dev) {
        nc_log("sw2xbox-video", "exit: GPU idle");
        g_hvk.t.vkDeviceWaitIdle(g_hvk.dev);   /* device calls: hakuX's table (volk loads instance functions only) */
        hle_present_set_overlay(NULL);
        hle_present_set_picture(NULL);
        sw2_front_close();
        if (!getenv("SW2XBOX_NOPCACHE_SAVE")) {   /* the pipeline cache, for the next start's hitches */
            extern void hle_back_save_caches(void);
            Thread th;
            nc_log("sw2xbox-video", "exit: saving the pipeline cache");
            if (R_SUCCEEDED(threadCreate(&th, (ThreadFunc)(void (*)(void *))hle_back_save_caches, NULL, NULL,
                                         8u << 20, 0x2C, -2)) && R_SUCCEEDED(threadStart(&th))) {
                threadWaitForExit(&th);
                threadClose(&th);
                nc_log("sw2xbox-video", "exit: pipeline cache saved");
            } else {
                nc_log("sw2xbox-video", "exit: no thread for the pipeline cache save");
            }
        }
        nc_log("sw2xbox-video", "exit: swapchain and surface");
        hle_present_shutdown();         /* before the device: the swapchain holds the window */
        g_hvk.t.vkDeviceWaitIdle(g_hvk.dev);   /* device calls: hakuX's table (volk loads instance functions only) */
        nc_log("sw2xbox-video", "exit: device");
        g_hvk.t.vkDestroyDevice(g_hvk.dev, NULL);
        g_hvk.dev = VK_NULL_HANDLE;
    }
    if (g_hvk.inst) {
        /* r23: vkDestroyInstance never returned after a guest run. The driver's own exit hook (__nx_gpu_exit,
         * main.c calls it at the end) closes the GPU sessions whether an instance is left or not. */
        nc_log("sw2xbox-video", "exit: instance left to the driver's exit hook");
        g_hvk.inst = VK_NULL_HANDLE;
    }
    nc_log("sw2xbox-video", "video: Vulkan device destroyed");
}

/* the boot's failure, for the log (the headless build keeps its own) */
const char *hl_fatal_text(void)
{
    extern const char *nc_hle_fatal(void);
    const char *f = nc_hle_fatal();
    return f ? f : "(no reason given)";
}

/* Stage "present": the display path alone, no emulator. The Vulkan device as the HLE GPU
 * makes it, the presenter on the default window, the screen cleared to green each refresh
 * for the given seconds (+ ends it sooner); then the device destroyed. */
bool sw2_video_display_test(unsigned seconds, PadState *pad, char *why, size_t why_len)
{
    sw2_video_init(APP_DIR_VIDEO "/hle");
    extern float sw2_clear_rgb[3];
    sw2_clear_rgb[0] = 0.0f, sw2_clear_rgb[1] = 0.6f, sw2_clear_rgb[2] = 0.2f;
    nc_log("sw2xbox-video", "display test: Vulkan init");
    const int r = hle_vk_init();
    if (r) {
        snprintf(why, why_len, "display test: Vulkan init failed (%d)", r);
        nc_log("sw2xbox-video", "%s", why);
        return false;
    }
    nc_log("sw2xbox-video", "display test: device up; presenting green for %u s (+ stops)", seconds);
    hle_disp_setup();
    hle_vk_set_ready();
    const uint64_t t0 = now_ns();
    unsigned frames = 0;
    while (now_ns() - t0 < (uint64_t)seconds * 1000000000ull && appletMainLoop()) {
        padUpdate(pad);
        if (padGetButtonsDown(pad) & HidNpadButton_Plus) {
            break;
        }
        sw2_video_frame();
        if (frames++ < 3 || frames % 120 == 0) {
            nc_log("sw2xbox-video", "display test: refresh %u done", frames);
        }
    }
    nc_log("sw2xbox-video", "display test: %u refreshes in %.1f s", frames, (now_ns() - t0) / 1e9);
    sw2_video_exit();
    snprintf(why, why_len, "display test: %u refreshes", frames);
    return true;
}

/* The agent loop's screen and the boot's precompile screen: lines of text (and a progress bar)
 * on the default window through libnx's framebuffer (no Vulkan), so the waits aren't black.
 * Closed before Vulkan takes the window. SW2XBOX_NOWAITSCREEN: none. */
static Framebuffer g_wait_fb;
static bool g_wait_on;

static bool g_wait_failed;   /* r181: no framebuffer for the waiting screen: the loop then exits rather than wait blind */
bool sw2_video_wait_screen_failed(void) { return g_wait_failed; }
static void wait_draw(const char *l1, const char *l2, unsigned done, unsigned total)
{
    extern void sw2_osd_text(uint32_t *, uint32_t, uint32_t, uint32_t, int, int, int, const char *);
    if (getenv("SW2XBOX_NOWAITSCREEN")) {
        return;
    }
    if (!g_wait_on) {
        /* after a game: only once the driver is closed (main.c gpu_close), one GPU session per process */
        const Result rc = framebufferCreate(&g_wait_fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2);
        if (R_FAILED(rc)) {
            nc_log("sw2xbox-video", "wait screen: no framebuffer (%x)", rc);
            g_wait_failed = true;
            return;
        }
        framebufferMakeLinear(&g_wait_fb);
        g_wait_on = true;
        nc_log("sw2xbox-video", "wait screen: on (%s)", l1);
    }
    u32 stride = 0;
    uint32_t *px = (uint32_t *)framebufferBegin(&g_wait_fb, &stride);
    if (!px) {
        return;
    }
    stride /= 4;
    for (uint32_t y = 0; y < 720; y++) {
        for (uint32_t x = 0; x < 1280; x++) {
            px[(size_t)y * stride + x] = 0xff201810u;
        }
    }
    sw2_osd_text(px, stride, 1280, 720, 64, 300, 3, l1);
    sw2_osd_text(px, stride, 1280, 720, 64, 360, 2, l2);
    if (total) {
        const uint32_t x0 = 64, y0 = 420, w = 1152, h = 24, fill = (uint32_t)((uint64_t)w * done / total);
        for (uint32_t y = y0; y < y0 + h; y++) {
            for (uint32_t x = x0; x < x0 + w; x++) {
                const bool edge = y == y0 || y == y0 + h - 1 || x == x0 || x == x0 + w - 1;
                px[(size_t)y * stride + x] = edge || x - x0 < fill ? 0xffffffffu : 0xff201810u;
            }
        }
    }
    framebufferEnd(&g_wait_fb);
}

void sw2_video_wait_screen(const char *l1, const char *l2)
{
    wait_draw(l1, l2, 0, 0);
}

/* The boot screen's progress: the precompile runs on the thread that starts the HLE (no frame
 * loop yet), so a thread of its own redraws the bar until the presenter takes the window. */
static Thread g_boot_th;
static volatile bool g_boot_stop, g_boot_th_on;
static Mutex g_wait_mu;

static void boot_thread(void *arg)
{
    (void)arg;
    extern void hle_pipe_progress(uint32_t *, uint32_t *);
    uint32_t last = UINT32_MAX;
    while (!g_boot_stop) {
        uint32_t done = 0, total = 0;
        hle_pipe_progress(&done, &total);
        if (total && done != last) {
            char l2[64];
            snprintf(l2, sizeof(l2), "Precompiling shaders: %u of %u", (unsigned)done, (unsigned)total);
            mutexLock(&g_wait_mu);
            if (g_wait_on && !g_boot_stop) {
                wait_draw("SW2XBOX: starting the game", l2, done, total);
            }
            mutexUnlock(&g_wait_mu);
            last = done;
        }
        svcSleepThread(100000000ll);
    }
}

void sw2_video_boot_screen(void)
{
    wait_draw("SW2XBOX: starting the game", "", 0, 0);
    g_boot_stop = false;
    if (g_wait_on && R_SUCCEEDED(threadCreate(&g_boot_th, boot_thread, NULL, NULL, 0x10000, 0x2C, -2))) {
        g_boot_th_on = R_SUCCEEDED(threadStart(&g_boot_th));
        if (!g_boot_th_on) {
            threadClose(&g_boot_th);
        }
    }
}

static void boot_thread_stop(void)
{
    if (g_boot_th_on) {
        g_boot_stop = true;
        threadWaitForExit(&g_boot_th);
        threadClose(&g_boot_th);
        g_boot_th_on = false;
    }
}

/* The game chooser (main.c): a title, the items (the chosen one marked and lit), a footer. */
void sw2_video_list_screen(const char *title, const char *const *items, int n, int sel, const char *foot)
{
    extern void sw2_osd_text(uint32_t *, uint32_t, uint32_t, uint32_t, int, int, int, const char *);
    if (!g_wait_on) {
        if (R_FAILED(framebufferCreate(&g_wait_fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2))) {
            nc_log("sw2xbox-video", "chooser: no framebuffer");
            return;
        }
        framebufferMakeLinear(&g_wait_fb);
        g_wait_on = true;
    }
    u32 stride = 0;
    uint32_t *px = (uint32_t *)framebufferBegin(&g_wait_fb, &stride);
    if (!px) {
        return;
    }
    stride /= 4;
    for (uint32_t y = 0; y < 720; y++) {
        for (uint32_t x = 0; x < 1280; x++) {
            px[(size_t)y * stride + x] = 0xff201810u;
        }
    }
    sw2_osd_text(px, stride, 1280, 720, 64, 64, 3, title);
    const int first = sel > 11 ? sel - 11 : 0;
    for (int i = first; i < n && i < first + 12; i++) {
        const int y = 150 + (i - first) * 40;
        if (i == sel) {
            for (uint32_t yy = (uint32_t)y - 6; yy < (uint32_t)y + 30; yy++) {
                for (uint32_t x = 48; x < 1232; x++) {
                    px[(size_t)yy * stride + x] = 0xffa04010u;   /* blue (ABGR) */
                }
            }
        }
        char line[80];
        snprintf(line, sizeof(line), "%s %.60s", i == sel ? ">" : " ", items[i]);
        sw2_osd_text(px, stride, 1280, 720, 64, y, 2, line);
    }
    sw2_osd_text(px, stride, 1280, 720, 64, 660, 2, foot);
    static bool shot;
    if (!shot && getenv("SW2XBOX_CHOOSER")) {   /* a test of the chooser: its screen as a BMP once */
        shot = true;
        FILE *f = fopen("sdmc:/switch/sw2xbox/agent/chooser.bmp", "wb");
        if (f) {
            uint8_t h[54] = {'B', 'M'};
            const uint32_t data = 1280 * 720 * 4, size = 54 + data;
            memcpy(h + 2, &size, 4);
            h[10] = 54, h[14] = 40;
            const int32_t w = 1280, hh = -720;
            memcpy(h + 18, &w, 4), memcpy(h + 22, &hh, 4);
            h[26] = 1, h[28] = 32;
            memcpy(h + 34, &data, 4);
            fwrite(h, 1, 54, f);
            static uint32_t row[1280];
            for (uint32_t y = 0; y < 720; y++) {
                for (uint32_t x = 0; x < 1280; x++) {
                    const uint32_t c = px[(size_t)y * stride + x];   /* ABGR -> BGRA */
                    row[x] = (c & 0xff00ff00u) | ((c & 0xff) << 16) | ((c >> 16) & 0xff);
                }
                fwrite(row, 4, 1280, f);
            }
            fclose(f);
        }
    }
    framebufferEnd(&g_wait_fb);
}

void sw2_video_wait_screen_bar(const char *l1, const char *l2, unsigned done, unsigned total)
{
    wait_draw(l1, l2, done, total);
}

bool sw2_video_wait_screen_is_on(void)
{
    return g_wait_on;
}

void sw2_video_wait_screen_off(void)
{
    boot_thread_stop();
    if (g_wait_on) {
        framebufferClose(&g_wait_fb);
        g_wait_on = false;
    }
}
