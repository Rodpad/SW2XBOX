/*
 * SW2XBOX's front end: SW2UI's game list, settings and in-game menu (the look and features of SW2PS2,
 * SW2SNES and SW2NES), drawn over the presenter's image with Vulkan (uigfx_vk). Used from the thread that
 * presents, one thread at a time: main (the list), the boot's thread (while a game loads), main (the game).
 */
#ifndef SW2_FRONT_H
#define SW2_FRONT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <switch.h>
#include "native/dev/usb.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- given by the video side (video/source/video.c) ---- */

/* The core's options, kept in settings.json (video.c). set changes one now where it can be (the display mode,
 * the aspect, the CPU clock...); the others take effect when a game starts. save writes the file with these
 * values (all SW2_OPT_COUNT), which may differ from the live ones while a game has settings of its own. */
enum {
    SW2_OPT_DISPLAY,        /* 0 60 Hz, 1 120 Hz, 2 VRR */
    SW2_OPT_STATS,          /* 0 off, 1 FPS, 2 full, 3 full + graph */
    SW2_OPT_PRECOMPILE,
    SW2_OPT_WIDESCREEN,     /* the console's widescreen setting */
    SW2_OPT_PROGRESSIVE,    /* 480p, 720p, 1080i */
    SW2_OPT_SURROUND,
    SW2_OPT_WS_PATCHES,     /* the public 16:9 patches */
    SW2_OPT_CPU_CLOCK,      /* 0 stock, 1 highest */
    SW2_OPT_RESOLUTION,     /* 0-3: 1x to 4x (a running game's too, from its next frame) */
    SW2_OPT_AA,             /* 0 off, 1 FXAA, 2 SMAA */
    SW2_OPT_UPSCALE,        /* 0 smooth, 1 sharp (SGSR) */
    SW2_OPT_LANGUAGE,       /* 0-8: XC_LANGUAGE 1-9 */
    SW2_OPT_ASPECT,         /* 0 automatic, 1 4:3, 2 16:9, 3 stretched */
    SW2_OPT_ASYNC_SHADERS,  /* shaders the game is missing built in the background (their draws skipped meanwhile) */
    /* The picture's (picture_vk.cpp), 0: as the console sent it */
    SW2_OPT_FILTER,         /* 0 off, 1-11: picture_vk.cpp's FILTERS */
    SW2_OPT_SCANLINES,      /* the CRT filters': 0 bold (240 lines), 1 fine (every line) */
    SW2_OPT_SIGNAL,         /* 0 RGB, 1 composite, 2 composite with dot crawl, 3 S-Video */
    SW2_OPT_BOOST,          /* brightness: 0-3 */
    SW2_OPT_CURVATURE,      /* 0-4 */
    SW2_OPT_CORNERS,        /* corner radius: 0-5 */
    SW2_OPT_CORNER_SOFT,    /* 0-3 */
    SW2_OPT_VIGNETTE,       /* 0-3 */
    SW2_OPT_VIGNETTE_SIZE,  /* 0-2 */
    SW2_OPT_SCALE,          /* 0 fit, 1 whole multiples of the console's lines */
    SW2_OPT_OVERSCAN,       /* 0-2 */
    SW2_OPT_BORDER,         /* TV border: 0 none, 1-10 */
    SW2_OPT_MOTION,         /* 0 off, 1 black frame insertion, 2 framegen, 3 framegen (low delay) */
    /* The console's, from the next start */
    SW2_OPT_REGION,         /* 0 the game's own, 1 North America, 2 Japan, 3 Europe and the rest (PAL) */
    SW2_OPT_PAL60,          /* a PAL console set to allow 60 Hz */
    SW2_OPT_COUNT
};
int sw2_opt_get(int id);
void sw2_opt_set(int id, int value);
void sw2_opt_save(const int values[SW2_OPT_COUNT]);

/* The window now, for the frame about to be built; false: no device. */
bool sw2_video_ui_target(uint32_t *w, uint32_t *h, bool *can_copy);
/* The picture's shape on the screen (width / height) for a frame of this size; 0: the window's own (stretched). */
float sw2_video_aspect(uint32_t fw, uint32_t fh);
int sw2_video_scale(void);          /* the resolution scale the game's frames have now: 1-4 */
/* Black frame insertion or frame generation can run now: the screen refreshes at a fixed 120 Hz (video.c asks
 * for that while SW2_OPT_MOTION is on), and *docked: on a TV. */
bool sw2_video_motion_ready(bool *docked);
/* Whether the screen is in a 120 Hz mode (fixed or VRR): the 120 fps patches need it. wait: before a game boots, a
 * mode still being changed to is waited for (the loading screen goes on). */
bool sw2_video_can_120(bool wait);
/* One present of the front end alone (no game yet), paced by the display. */
void sw2_video_ui_present(void);
/* The stats overlay's text (level 1-3), one or more lines; "" before the first second. */
void sw2_video_stats_text(int level, char *out, size_t len);
/* The times between the game's own new pictures, in ms, since *seq: how many were put in out. */
int sw2_video_frame_times(unsigned *seq, float *out, int max);
/* The shaders being compiled before a game starts: total 0 when there are none. */
void sw2_video_precompile(uint32_t *done, uint32_t *total);

/* The mods (headless/source/mods_sw2.c), once the running game's are known. */
unsigned sw2_mods_count(void);
const char *sw2_mods_name(unsigned i);
bool sw2_mods_on(unsigned i);
void sw2_mods_toggle(unsigned i);
/* The running game's frame rate patches (not among the mods above), lowest rate first; 0: it has none. */
unsigned sw2_mods_fps_count(void);
int sw2_mods_fps_rate(unsigned i);
/* The chosen one's rate, 0 off: this game's alone, from its next start. */
int sw2_mods_fps(void);
void sw2_mods_fps_set(int rate);
/* A disc image's title ID (its default.xbe's certificate); false if it isn't an Xbox disc. */
bool sw2_disc_title_id(const char *path, uint32_t *id);

/* ---- the front end (front.cpp) ---- */

/* On the HLE device (made already). self: this NRO's path, "" when unknown. false: stays off. */
bool sw2_front_open(const char *self);
void sw2_front_close(void);         /* the GPU idle, before the device goes */
bool sw2_front_on(void);

/* The game list, until a game is chosen (true, its image in path) or the app is to end (false). */
bool sw2_front_run(char *path, size_t len);
/* A game started without the list (the agent's runs): the menu, stats and controls, but not its own settings
 * (a benchmark's are the request's). */
void sw2_front_game(const char *path);

/* A frame while a game loads (the boot's thread): the fade out, "Loading", the precompile's bar. */
void sw2_front_loading_frame(void);
void sw2_front_game_shown(void);    /* the game's first picture is up: fade it in */

/* In the game, on the presenting thread. frame: builds what goes over the picture (before the present).
 * input: once a loop, with player 1's controller (updated): the menu, players 2-4 (nc_pad_set), rumble, who is
 * connected; player 1's pad in *p1 (released while the menu is open). wants_frames: something moves over the
 * picture, so present even when the game has no new one. */
void sw2_front_frame(void);
void sw2_front_input(PadState *pad1, NcPadState *p1);
bool sw2_front_wants_frames(void);
bool sw2_front_menu_open(void);
bool sw2_front_playing(void);       /* the game alone is on the screen: no menu, fade or loading over it */
void sw2_front_note(const char *text, unsigned seconds);     /* a message; 0: until the next */

/* What the player asked for in the game: 0 nothing, 1 the game to end. */
bool sw2_front_quit_wanted(void);
/* The game ended (why: shown when it failed, else NULL): what comes next, decided here and kept for the next
 * start. true: start this NRO again (the list, or the same game after Reset). */
bool sw2_front_ended(const char *why);
void sw2_front_relaunching(void);   /* before it: the title starts another of its programs: the same game again, at once */
void sw2_front_forget_next(void);   /* it can't start again after all */

#ifdef __cplusplus
}
#endif
#endif
