/*
 * SW2XBOX: hakuX's mods (third_party/hakux/mods/README.md) from the SD card.
 *
 *   sdmc:/switch/sw2xbox/mods/<TITLE ID>.<VERSION>/<mod>/mod.txt (and files/)
 *   sdmc:/switch/sw2xbox/mods/<TITLE ID>.<VERSION>/enabled.txt   the mods on, one id a line
 *   romfs:/mods/<TITLE ID>.<VERSION>/<mod>/                      the ones in the app (ui/romfs/mods); the card's
 *                                                                mod of the same name goes before it
 *
 * A mod that says "fps: 60" or "fps: 120" (or is called 60fps or 120fps, as hakuX's are) is a frame rate patch:
 * the menu shows those as one choice (sw2_mods_fps_*), not in the mods' list. All are off until chosen.
 *
 * Before the title boots (sw2_mods_prepare): the disc's game key from default.xbe's
 * certificate, its mods listed, and the manifest hakuX's core reads (nc_mods_set_manifest)
 * written from the enabled ones' mod.txt and files/. The settings menu turns mods on and off
 * (enabled.txt; the next start applies them).
 */
#include "native/core/nc.h"
#include "native/core/mods.h"
#include "native/core/xdvdfs.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define MODS_DIR "sdmc:/switch/sw2xbox/mods"
#define MANIFEST MODS_DIR "/manifest.txt"
#define APP_MODS_DIR "romfs:/mods"
#define MODS_MAX 16

static char g_key[32];
static uint8_t *g_xbe;                  /* default.xbe, while the manifest is written */
static size_t g_xbe_size;
static bool g_wide;                     /* an enabled mod says "aspect: 16:9" */                  /* "4D530004.9" */
static unsigned g_n;
static struct {
    char id[64];
    char name[64];
    const char *root;                   /* MODS_DIR or APP_MODS_DIR */
    int fps;                            /* a frame rate patch: 60 or 120, else 0 */
    bool on;
} g_mods[MODS_MAX];

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* default.xbe's certificate: title ID (+0x08) and version (+0xAC). */
static bool game_key(int fd, char *out, size_t cap)
{
    NcDisc d;
    const int dfd = dup(fd);
    if (dfd < 0 || !nc_disc_open(&d, dfd)) {
        if (dfd >= 0) {
            close(dfd);
        }
        return false;
    }
    NcDiscFile f;
    static uint8_t hdr[0x1000];
    bool ok = false;
    if (nc_disc_find(&d, "\\default.xbe", &f) && f.size >= sizeof(hdr) && nc_disc_read(&d, &f, 0, hdr, sizeof(hdr))) {
        const uint32_t base = rd32(hdr + 0x104), cert = rd32(hdr + 0x118) - base;
        if (cert + 0xB0 <= sizeof(hdr)) {
            snprintf(out, cap, "%08X.%u", rd32(hdr + cert + 0x08), rd32(hdr + cert + 0xAC));
            ok = true;
        }
    }
    free(g_xbe);
    g_xbe = NULL;
    g_xbe_size = 0;
    if (ok && f.size <= (16u << 20) && (g_xbe = malloc(f.size)) && nc_disc_read(&d, &f, 0, g_xbe, f.size)) {
        g_xbe_size = f.size;            /* for the mods' "find:" lines */
    }
    nc_disc_close(&d);
    return ok;
}

/* A disc image's title ID, for the front end's box art (its own thread): nothing shared with the above. */
bool sw2_disc_title_id(const char *path, uint32_t *id)
{
    NcDisc d;
    const int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    if (!nc_disc_open(&d, fd)) {
        close(fd);
        return false;
    }
    NcDiscFile f;
    uint8_t *hdr = malloc(0x1000);
    bool ok = false;
    if (hdr && nc_disc_find(&d, "\\default.xbe", &f) && f.size >= 0x1000 && nc_disc_read(&d, &f, 0, hdr, 0x1000)) {
        const uint32_t cert = rd32(hdr + 0x118) - rd32(hdr + 0x104);
        if (cert <= 0x1000 - 0x0C) {
            *id = rd32(hdr + cert + 0x08);
            ok = true;
        }
    }
    free(hdr);
    nc_disc_close(&d);
    return ok;
}

static void trim(char *s)
{
    s[strcspn(s, "\r\n")] = 0;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = 0;
    }
}

static void load_enabled(void)
{
    char path[256], line[128];
    snprintf(path, sizeof(path), MODS_DIR "/%s/enabled.txt", g_key);
    FILE *f = fopen(path, "r");
    if (!f) {
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        for (unsigned i = 0; i < g_n; i++) {
            if (!strcmp(line, g_mods[i].id)) {
                g_mods[i].on = true;
            }
        }
    }
    fclose(f);
}

static void save_enabled(void)
{
    char path[256], tmp[260];
    mkdir(MODS_DIR, 0777);              /* (the app's own mods need no folder on the card until now) */
    snprintf(path, sizeof(path), MODS_DIR "/%s", g_key);
    mkdir(path, 0777);
    snprintf(path, sizeof(path), MODS_DIR "/%s/enabled.txt", g_key);
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    FILE *f = fopen(tmp, "w");
    if (!f) {
        nc_log("sw2xbox-mods", "%s can't be written", tmp);
        return;
    }
    for (unsigned i = 0; i < g_n; i++) {
        if (g_mods[i].on) {
            fprintf(f, "%s\n", g_mods[i].id);
        }
    }
    fclose(f);
    remove(path);
    rename(tmp, path);
}

/* files/ of a mod: "file <TAB> <disc path> <TAB> <host file>" for each, folders walked. */
static void manifest_files(FILE *out, const char *host, const char *disc)
{
    DIR *d = opendir(host);
    if (!d) {
        return;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') {
            continue;
        }
        char h[512], g[512];
        snprintf(h, sizeof(h), "%s/%s", host, e->d_name);
        snprintf(g, sizeof(g), "%s%s%s", disc, disc[0] ? "\\" : "", e->d_name);
        struct stat st;
        if (stat(h, &st) == 0 && S_ISDIR(st.st_mode)) {
            manifest_files(out, h, g);
        } else {
            fprintf(out, "file\t%s\t%s\n", g, h);
        }
    }
    closedir(d);
}

static int hexbytes(const char *s, uint8_t *b, int cap)
{
    int n = 0;
    while (*s && n < cap) {
        while (*s == ' ') {
            s++;
        }
        if (!s[0] || !s[1]) {
            break;
        }
        char h[3] = {s[0], s[1], 0};
        char *e;
        const long v = strtol(h, &e, 16);
        if (*e) {
            return -1;
        }
        b[n++] = (uint8_t)v;
        s += 2;
    }
    return n;
}

/* A file offset of default.xbe as the VA it loads at (its headers or a section's raw data). */
static bool xbe_va(uint32_t off, uint32_t len, uint32_t *va)
{
    const uint32_t base = rd32(g_xbe + 0x104), hdr = rd32(g_xbe + 0x108);
    if (off + len <= hdr) {
        *va = base + off;
        return true;
    }
    const uint32_t n = rd32(g_xbe + 0x11C), tab = rd32(g_xbe + 0x120) - base;
    for (uint32_t i = 0; i < n && tab + (i + 1) * 0x38 <= g_xbe_size; i++) {
        const uint8_t *h = g_xbe + tab + i * 0x38;
        const uint32_t sva = rd32(h + 4), raw = rd32(h + 0xC), rsz = rd32(h + 0x10);
        if (off >= raw && off + len <= raw + rsz) {
            *va = sva + (off - raw);
            return true;
        }
    }
    return false;
}

/* "find: <old bytes> -> <new bytes>" (default.xbe only): every place the old bytes are in
 * the XBE, as the usual "VA: old -> new" patch lines (a byte-pattern patch, as the community's
 * patchers apply them to the file). */
static void find_lines(FILE *out, const char *xbe, const char *id, const char *spec)
{
    uint8_t old[128], neu[128];
    const char *arrow = strstr(spec, "->");
    char a[400];
    if (!arrow || (size_t)(arrow - spec) >= sizeof(a)) {
        return;
    }
    memcpy(a, spec, (size_t)(arrow - spec));
    a[arrow - spec] = 0;
    const int no = hexbytes(a, old, sizeof(old)), nn = hexbytes(arrow + 2, neu, sizeof(neu));
    if (no <= 0 || no != nn || strcasecmp(xbe, "default.xbe") || !g_xbe) {
        nc_log("sw2xbox-mods", "%s: find line skipped (bytes %d / %d, %s)", id, no, nn, g_xbe ? xbe : "no XBE");
        return;
    }
    unsigned hits = 0;
    for (size_t off = 0; off + (size_t)no <= g_xbe_size; off++) {
        if (memcmp(g_xbe + off, old, (size_t)no)) {
            continue;
        }
        uint32_t va;
        if (!xbe_va((uint32_t)off, (uint32_t)no, &va)) {
            continue;
        }
        fprintf(out, "patch\t%s\t%s\t0x%08X:", xbe, id, va);
        for (int i = 0; i < no; i++) {
            fprintf(out, " %02X", old[i]);
        }
        fprintf(out, " ->");
        for (int i = 0; i < no; i++) {
            fprintf(out, " %02X", neu[i]);
        }
        fprintf(out, "\n");
        hits++;
    }
    nc_log("sw2xbox-mods", "%s: find %d bytes: %u in default.xbe", id, no, hits);
}

static void manifest_mod(FILE *out, const char *root, const char *id)
{
    char path[256], line[512], xbe[128] = "";
    snprintf(path, sizeof(path), "%s/%s/%s/files", root, g_key, id);
    manifest_files(out, path, "");
    snprintf(path, sizeof(path), "%s/%s/%s/mod.txt", root, g_key, id);
    FILE *f = fopen(path, "r");
    if (!f) {
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        char *s = line;
        while (*s == ' ' || *s == '\t') {
            s++;
        }
        if (!*s || *s == '#') {
            continue;
        }
        if (*s == '[') {
            char *end = strchr(s, ']');
            if (end) {
                *end = 0;
                snprintf(xbe, sizeof(xbe), "%s", s + 1);
            }
            continue;
        }
        if (!xbe[0]) {
            if (!strncmp(s, "aspect:", 7) && strstr(s, "16:9")) {
                g_wide = true;
            }
            if (!strncmp(s, "refresh:", 8)) {
                fprintf(out, "refresh\t%d\n", atoi(s + 8));
            }
            continue;
        }
        if (!strncmp(s, "find:", 5)) {
            find_lines(out, xbe, id, s + 5);
            continue;
        }
        fprintf(out, "patch\t%s\t%s\t%s\n", xbe, id, s);
    }
    fclose(f);
}

/* OgXHD's databases (icup321/XboxGraphicalPatches, !OgXHD/wdb.dat: 16:9): sections ":<title ID>",
 * then pairs of lines, the bytes to find and the bytes that replace them (every place in
 * default.xbe), "'" comments, ":end" last. Used as they are: no per-game conversion. Not
 * bundled (the collection has no licence): tools/fetch-patches.sh puts them on the card. */
#define PATCH_DIR "sdmc:/switch/sw2xbox/patches"
static bool g_db_on = true;

void sw2_mods_set_db(bool on)
{
    g_db_on = on;
}

static void db_lines(FILE *out, const char *path, const char *what, bool wide)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return;
    }
    char tid[16];
    snprintf(tid, sizeof(tid), "%.8s", g_key);  /* the title ID of "4D530004.9" */
    char line[1024], find[1024];
    bool mine = false, have_find = false;
    unsigned pairs = 0;
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (line[0] == '\'' || !line[0]) {
            continue;
        }
        if (line[0] == ':') {
            mine = !strcasecmp(line + 1, tid);
            have_find = false;
            continue;
        }
        if (!mine) {
            continue;
        }
        if (!have_find) {
            snprintf(find, sizeof(find), "%s", line);
            have_find = true;
            continue;
        }
        have_find = false;
        /* "AABB.." and "CCDD.." as "AA BB .. -> CC DD .." for find_lines */
        static char spec[3200];
        size_t n = 0;
        for (const char *p = find; p[0] && p[1] && n + 4 < sizeof(spec) / 2; p += 2) {
            n += (size_t)snprintf(spec + n, sizeof(spec) - n, "%c%c ", p[0], p[1]);
        }
        n += (size_t)snprintf(spec + n, sizeof(spec) - n, "->");
        for (const char *p = line; p[0] && p[1] && n + 4 < sizeof(spec); p += 2) {
            n += (size_t)snprintf(spec + n, sizeof(spec) - n, " %c%c", p[0], p[1]);
        }
        find_lines(out, "default.xbe", what, spec);
        pairs++;
    }
    fclose(f);
    if (pairs) {
        g_wide |= wide;
        nc_log("sw2xbox-mods", "%s: %s patches from %s: %u", g_key, what, path, pairs);
    }
}

/* A 120 fps patch is for a screen in a 120 Hz mode: in another it isn't applied for this run. It stays chosen
 * (enabled.txt, the menu's row) for the starts in such a mode. A test run's SW2XBOX_FPS goes as asked. */
extern bool sw2_video_can_120(bool wait) __attribute__((weak));     /* (video.c: not in the headless app) */
static bool g_no120;

static bool applied(unsigned i)
{
    return g_mods[i].on && !(g_no120 && g_mods[i].fps == 120);
}

/* A frame-rate mod's state goes into Halo's checkpoint (Partition5's savegame.bin: its objects
 * point into the mod's buffers), and that checkpoint, loaded in a later run, killed the app at
 * the level load (r103-r105; fine once it was moved away). So a checkpoint left by a run with
 * mods on is moved aside (renamed, never deleted) at the next start; the save on E: stays. */
static void checkpoint_guard(unsigned on)
{
    if (strncmp(g_key, "4D530004", 8)) {
        return;                         /* the file is Halo's: another game's mods have no part in it */
    }
    char p5[200], mark[240], cp[240];
    snprintf(p5, sizeof(p5), "%s/Partition5", getenv("SW2XBOX_HDD") ? getenv("SW2XBOX_HDD") : "sdmc:/switch/sw2xbox/hdd");
    snprintf(mark, sizeof(mark), "%s/.sw2xbox-mods-%.8s", p5, g_key);   /* per title: another game's run leaves it be */
    snprintf(cp, sizeof(cp), "%s/savegame.bin", p5);
    char was[256] = "";
    FILE *f = fopen(mark, "r");
    if (f) {
        if (!fgets(was, sizeof(was), f)) {
            was[0] = 0;
        }
        fclose(f);
        trim(was);
    }
    struct stat st;
    if (was[0] && stat(cp, &st) == 0) {
        char to[260];
        for (unsigned i = 1; i < 1000; i++) {
            snprintf(to, sizeof(to), "%s.mods-%u", cp, i);
            if (stat(to, &st) != 0) {
                break;
            }
        }
        const int r = rename(cp, to);
        nc_log("sw2xbox-mods", "the checkpoint of a run with mods on (%s) moved aside to %s%s", was, to,
               r ? " (failed)" : "");
    }
    f = fopen(mark, "w");
    if (f) {
        for (unsigned i = 0; i < g_n && on; i++) {
            if (applied(i)) {
                fprintf(f, "%s ", g_mods[i].id);
            }
        }
        fprintf(f, "\n");
        fclose(f);
    }
}

static void write_manifest(void)
{
    FILE *out = fopen(MANIFEST, "w");
    if (!out) {
        nc_log("sw2xbox-mods", "the manifest can't be written");
        return;
    }
    unsigned on = 0;
    g_wide = false;
    for (unsigned i = 0; i < g_n; i++) {      /* folder-name order, as hakuX's app */
        if (applied(i)) {
            manifest_mod(out, g_mods[i].root, g_mods[i].id);
            on++;
        }
    }
    checkpoint_guard(on);
    if (g_db_on) {
        db_lines(out, PATCH_DIR "/wdb.dat", "widescreen", true);  /* OgXHD's 16:9 database */
    }
    fclose(out);
    nc_mods_set_manifest(MANIFEST);
    free(g_xbe);
    g_xbe = NULL;
    g_xbe_size = 0;
    nc_log("sw2xbox-mods", "%s: %u mods, %u on", g_key, g_n, on);
}

static int by_id(const void *a, const void *b)
{
    return strcmp(((const char *)a), ((const char *)b));
}

static void list_mods(const char *root)
{
    char dir[256];
    snprintf(dir, sizeof(dir), "%s/%s", root, g_key);
    DIR *d = opendir(dir);
    if (!d) {
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) && g_n < MODS_MAX) {
        char txt[512];
        bool have = e->d_name[0] == '.';
        for (unsigned i = 0; i < g_n && !have; i++) {
            have = !strcasecmp(g_mods[i].id, e->d_name);    /* the card's */
        }
        snprintf(txt, sizeof(txt), "%s/%s/mod.txt", dir, e->d_name);
        FILE *f = have ? NULL : fopen(txt, "r");
        if (!f) {
            continue;
        }
        snprintf(g_mods[g_n].id, sizeof(g_mods[g_n].id), "%s", e->d_name);
        snprintf(g_mods[g_n].name, sizeof(g_mods[g_n].name), "%s", e->d_name);
        g_mods[g_n].root = root;
        g_mods[g_n].fps = !strcasecmp(e->d_name, "60fps") ? 60 : !strcasecmp(e->d_name, "120fps") ? 120 : 0;
        g_mods[g_n].on = false;
        char line[512];
        while (fgets(line, sizeof(line), f) && line[0] != '[') {
            if (!strncmp(line, "name:", 5)) {
                char *v = line + 5;
                while (*v == ' ') {
                    v++;
                }
                trim(v);
                snprintf(g_mods[g_n].name, sizeof(g_mods[g_n].name), "%s", v);
            } else if (!strncmp(line, "fps:", 4)) {
                const int v = atoi(line + 4);
                g_mods[g_n].fps = v == 60 || v == 120 ? v : 0;
            }
        }
        fclose(f);
        g_n++;
    }
    closedir(d);
}

void sw2_mods_prepare(int fd)
{
    g_n = 0;
    g_key[0] = 0;
    if (!game_key(fd, g_key, sizeof(g_key))) {
        nc_log("sw2xbox-mods", "no game key (default.xbe's certificate): no mods");
        return;
    }
    list_mods(MODS_DIR);
    list_mods(APP_MODS_DIR);            /* (nothing while romfs isn't mounted: a run without the front end) */
    qsort(g_mods, g_n, sizeof(g_mods[0]), by_id);
    if (!getenv("SW2XBOX_NOMODS")) {   /* the test switch: every mod off for this run */
        load_enabled();
    }
    const char *fps = getenv("SW2XBOX_FPS");    /* a test run's frame rate patch: 0, 60 or 120, not saved */
    int first = 0;
    for (unsigned i = 0; i < g_n; i++) {
        if (g_mods[i].fps && fps) {
            g_mods[i].on = g_mods[i].fps == atoi(fps);
        }
        if (g_mods[i].fps && g_mods[i].on) {
            g_mods[i].on = !first;              /* one at most */
            first = first ? first : g_mods[i].fps;
        }
    }
    g_no120 = !fps && first == 120 && sw2_video_can_120 && !sw2_video_can_120(true);
    if (g_no120) {
        nc_log("sw2xbox-mods", "%s: no 120 Hz mode: the 120 fps patch stays off for this run", g_key);
    }
    write_manifest();
}

/* The n-th mod that isn't a frame rate patch: the mods' list. */
static int listed(unsigned n)
{
    for (unsigned i = 0; i < g_n; i++) {
        if (!g_mods[i].fps && n-- == 0) {
            return (int)i;
        }
    }
    return -1;
}

unsigned sw2_mods_count(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < g_n; i++) {
        n += !g_mods[i].fps;
    }
    return n;
}

const char *sw2_mods_name(unsigned n)
{
    const int i = listed(n);
    return i >= 0 ? g_mods[i].name : "";
}

bool sw2_mods_on(unsigned n)
{
    const int i = listed(n);
    return i >= 0 && g_mods[i].on;
}

/* The running game's frame rate patches: the rates there are (60, then 120), the one chosen (0: off), and the
 * choice, saved now and applied at the next start. */
static bool has_fps(int rate)
{
    for (unsigned i = 0; i < g_n; i++) {
        if (g_mods[i].fps == rate) {
            return true;
        }
    }
    return false;
}

unsigned sw2_mods_fps_count(void)
{
    return (unsigned)has_fps(60) + (unsigned)has_fps(120);
}

int sw2_mods_fps_rate(unsigned i)
{
    return i >= sw2_mods_fps_count() ? 0 : i == 0 && has_fps(60) ? 60 : 120;
}

int sw2_mods_fps(void)
{
    for (unsigned i = 0; i < g_n; i++) {
        if (g_mods[i].fps && g_mods[i].on) {
            return g_mods[i].fps;
        }
    }
    return 0;
}

static void clashes_off(unsigned i);

void sw2_mods_fps_set(int rate)
{
    if (rate == sw2_mods_fps() || (rate && !has_fps(rate))) {
        return;
    }
    bool done = false;
    for (unsigned i = 0; i < g_n; i++) {
        if (g_mods[i].fps) {
            g_mods[i].on = rate && !done && g_mods[i].fps == rate;
            done |= g_mods[i].on;
            if (g_mods[i].on) {
                clashes_off(i);
            }
        }
    }
    save_enabled();
    nc_log("sw2xbox-mods", "%s: frame rate patch %d (at the next start)", g_key, rate);
}

/* A mod's patched byte ranges (per XBE), for the clashes: up to RANGES of them. */
#define RANGES 256
typedef struct {
    char xbe[64];
    uint32_t lo, hi;
} Range;

static unsigned mod_ranges(const char *root, const char *id, Range *r)
{
    char path[256], line[512], xbe[64] = "";
    unsigned n = 0;
    snprintf(path, sizeof(path), "%s/%s/%s/mod.txt", root, g_key, id);
    FILE *f = fopen(path, "r");
    if (!f) {
        return 0;
    }
    while (fgets(line, sizeof(line), f) && n < RANGES) {
        trim(line);
        char *s = line;
        while (*s == ' ' || *s == '\t') {
            s++;
        }
        if (*s == '[') {
            char *end = strchr(s, ']');
            if (end) {
                *end = 0;
                snprintf(xbe, sizeof(xbe), "%s", s + 1);
            }
            continue;
        }
        if (!xbe[0] || strncmp(s, "0x", 2)) {
            continue;
        }
        char *colon = strchr(s, ':');
        if (!colon) {
            continue;
        }
        const uint32_t va = (uint32_t)strtoul(s, NULL, 16);
        const char *bytes = strstr(colon, "->");
        bytes = bytes ? bytes + 2 : colon + 1;
        unsigned nb = 0;
        for (const char *p = bytes; *p; p++) {
            if (*p != ' ' && (p == bytes || p[-1] == ' ')) {
                nb++;
            }
        }
        if (nb) {
            snprintf(r[n].xbe, sizeof(r[n].xbe), "%s", xbe);
            r[n].lo = va;
            r[n].hi = va + nb;
            n++;
        }
    }
    fclose(f);
    return n;
}

/* Two mods clash when they patch the same bytes (Halo's 60 and 120 fps). */
static bool mods_clash(unsigned a, unsigned b)
{
    static Range ra[RANGES], rb[RANGES];
    const unsigned na = mod_ranges(g_mods[a].root, g_mods[a].id, ra), nb = mod_ranges(g_mods[b].root, g_mods[b].id, rb);
    for (unsigned i = 0; i < na; i++) {
        for (unsigned j = 0; j < nb; j++) {
            if (!strcasecmp(ra[i].xbe, rb[j].xbe) && ra[i].lo < rb[j].hi && rb[j].lo < ra[i].hi) {
                return true;
            }
        }
    }
    return false;
}

static void clashes_off(unsigned i)
{
    for (unsigned j = 0; j < g_n; j++) {
        if (j != i && g_mods[j].on && mods_clash(i, j)) {
            g_mods[j].on = false;
            nc_log("sw2xbox-mods", "%s: %s off (it patches the same bytes as %s)", g_key, g_mods[j].id, g_mods[i].id);
        }
    }
}

/* The menu's toggle: saved now, applied at the next start. Turning one on turns off those
 * that patch the same bytes. */
void sw2_mods_toggle(unsigned n)
{
    const int i = listed(n);
    if (i >= 0) {
        g_mods[i].on = !g_mods[i].on;
        if (g_mods[i].on) {
            clashes_off((unsigned)i);
        }
        save_enabled();
        nc_log("sw2xbox-mods", "%s: %s %s (at the next start)", g_key, g_mods[i].id, g_mods[i].on ? "on" : "off");
    }
}

/* An enabled mod makes the picture 16:9 ("aspect: 16:9"): the presenter shows it so. */
bool sw2_mods_widescreen(void)
{
    return g_wide;
}
