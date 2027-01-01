/* headless/source/mods_sw2.c on the Mac: the frame rate patches' choice, kept apart from the mods' list.
 * Run in an empty directory (sdmc:/ and romfs:/ are folders there) with an Xbox disc image as the argument. */
#include "native/core/nc.h"
#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
void nc_log(const char *t, const char *f, ...) { va_list a; va_start(a, f); printf("  %s: ", t); vprintf(f, a); puts(""); va_end(a); }
void nc_mods_set_manifest(const char *p) { (void)p; }
void sw2_mods_prepare(int);
unsigned sw2_mods_count(void), sw2_mods_fps_count(void);
const char *sw2_mods_name(unsigned);
bool sw2_mods_on(unsigned);
void sw2_mods_toggle(unsigned), sw2_mods_fps_set(int);
int sw2_mods_fps_rate(unsigned), sw2_mods_fps(void);
static void mod(const char *root, const char *id, const char *text)
{
    char p[300];
    snprintf(p, sizeof p, "mkdir -p '%s/%s'", root, id); system(p);
    snprintf(p, sizeof p, "%s/%s/mod.txt", root, id);
    FILE *f = fopen(p, "w"); fputs(text, f); fclose(f);
}
static bool manifest_has(const char *s)
{
    char b[65536]; FILE *f = fopen("sdmc:/switch/sw2xbox/mods/manifest.txt", "r");
    b[fread(b, 1, sizeof b - 1, f)] = 0; fclose(f); return strstr(b, s);
}
static bool g_can = true, g_waited;
bool sw2_video_can_120(bool wait) { g_waited |= wait; return g_can; }
int main(int c, char **v)
{
    const int fd = open(v[1], O_RDONLY); assert(c == 2 && fd >= 0);
    const char *app = "romfs:/mods/" KEY, *card = "sdmc:/switch/sw2xbox/mods/" KEY;
    system("mkdir -p sdmc:/switch/sw2xbox");
    sw2_mods_prepare(fd);               /* nothing anywhere, no mods folder either */
    assert(!sw2_mods_fps_count() && !sw2_mods_count() && !sw2_mods_fps());
    mod(app, "120fps", "name: 120 fps\nfps: 120\nrefresh: 120\n\n[default.xbe]\n0x00011000: 33 C0 -> 90 90\n");
    sw2_mods_prepare(fd);
    assert(sw2_mods_fps_count() == 1 && sw2_mods_fps_rate(0) == 120 && !sw2_mods_fps() && !sw2_mods_count());
    sw2_mods_fps_set(60); assert(!sw2_mods_fps());      /* there is none */
    sw2_mods_fps_set(120); assert(sw2_mods_fps() == 120);
    sw2_mods_prepare(fd); assert(sw2_mods_fps() == 120 && manifest_has("refresh\t120") && manifest_has("0x00011000"));
    mod(app, "60fps", "name: 60 fps\n[default.xbe]\n0x00012000: 00 -> 01\n");      /* by its name; other bytes */
    mod(app, "wide", "name: Wide\n[default.xbe]\n0x00011001: C0 -> 01\n");         /* clashes with 120 */
    mod(card, "120fps", "name: mine\nfps: 120\n[default.xbe]\n0x00011000: 33 C0 -> 91 91\n");
    sw2_mods_prepare(fd);
    assert(sw2_mods_fps_count() == 2 && sw2_mods_fps_rate(0) == 60 && sw2_mods_fps_rate(1) == 120 && !sw2_mods_fps_rate(2));
    assert(sw2_mods_fps() == 120 && manifest_has("91 91") && !manifest_has("refresh"));     /* the card's goes first */
    assert(sw2_mods_count() == 1 && !strcmp(sw2_mods_name(0), "Wide") && !sw2_mods_on(0));
    sw2_mods_fps_set(60); assert(sw2_mods_fps() == 60);
    sw2_mods_toggle(0); assert(sw2_mods_on(0) && sw2_mods_fps() == 60);
    sw2_mods_fps_set(120); assert(sw2_mods_fps() == 120 && !sw2_mods_on(0));
    sw2_mods_toggle(0); assert(sw2_mods_on(0) && !sw2_mods_fps());
    sw2_mods_fps_set(60); sw2_mods_fps_set(0); assert(!sw2_mods_fps());
    sw2_mods_prepare(fd); assert(!sw2_mods_fps() && sw2_mods_on(0) && !manifest_has("refresh"));
    setenv("SW2XBOX_FPS", "60", 1); sw2_mods_prepare(fd); assert(sw2_mods_fps() == 60 && manifest_has("0x00012000"));
    unsetenv("SW2XBOX_FPS"); sw2_mods_prepare(fd); assert(!sw2_mods_fps());
    /* a screen that isn't in a 120 Hz mode: 120 stays chosen and isn't applied; 60 is, and the other mods */
    sw2_mods_fps_set(120); g_can = false; g_waited = false; sw2_mods_prepare(fd);
    assert(g_waited && sw2_mods_fps() == 120 && !manifest_has("91 91"));
    sw2_mods_prepare(fd); assert(sw2_mods_fps() == 120);        /* (and saved) */
    setenv("SW2XBOX_FPS", "120", 1); sw2_mods_prepare(fd); assert(manifest_has("91 91")); unsetenv("SW2XBOX_FPS");
    g_can = true; sw2_mods_prepare(fd); assert(sw2_mods_fps() == 120 && manifest_has("91 91"));
    sw2_mods_fps_set(60); g_can = false; g_waited = false; sw2_mods_prepare(fd);
    assert(!g_waited && sw2_mods_fps() == 60 && manifest_has("0x00012000"));
    puts("mods: passed");
}
