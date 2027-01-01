// SW2XBOX's front end: the game list, settings and in-game menu of the SW2 emulators (SW2PS2's main.cpp,
// adapted), on the shared screens of SW2UI (sw2ui/source/*.inc) and uigfx_vk's Vulkan drawing. See front.h.
#include <switch.h>
#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "front.h"
#include "front_vk.h"
#include "uigfx.h"
#include "uigfx_vk.h"
#include "picture_vk.h"
#include "json.h"
#include "boxart.h"
#include "updater.h"
extern "C" {
#include "native/core/cheats.h"
#include "native/core/irq.h"
#include "native/dev/dev.h"
unsigned char* stbi_load(const char* filename, int* x, int* y, int* comp, int req_comp);
void stbi_image_free(void* retval_from_stbi_load);
int stbi_info(const char* filename, int* x, int* y, int* comp);
void nc_log(const char* tag, const char* fmt, ...);
}

#ifndef APP_VERSION
#define APP_VERSION "0.0.0"
#endif

using std::string;
using std::vector;
using gfx::Color;

/* ---------------- Constants ---------------- */
static const char* DEFAULT_ROM_DIR = "sdmc:/roms/xbox";
static string romDir = DEFAULT_ROM_DIR;  // any folder can be chosen in Settings
static const char* DATA_DIR = "sdmc:/switch/sw2xbox";
// Npad button bits.
enum { B_A = 1, B_B = 2, B_X = 4, B_Y = 8, B_L = 64, B_R = 128, B_PLUS = 1024, B_MINUS = 2048,
       B_LEFT = 4096, B_UP = 8192, B_RIGHT = 16384, B_DOWN = 32768, B_SL = 65536, B_SU = 131072, B_SR = 262144, B_SD = 524288 };

// Colours: set by the theme (Settings -> App -> Theme).
static uint32_t C_BG, C_PANEL, C_LINE, C_TEXT, C_DIM, C_ACCENT, C_SEL;
// name; colours; the face buttons' icon colours (0: the usual); border: how thick its borders are; italic: slanted
// text; key / keyInk: every button icon's fill and letters (0: the usual), faceInk: the face colours are the
// letters' (on key); square: square corners; font / fontBold: its own (romfs:/fonts) and a variable font's weights.
struct Theme {
  const char* name; uint32_t bg, panel, line, text, dim, accent, sel;
  uint32_t faceA = 0, faceB = 0, faceX = 0, faceY = 0; float border = 1.6f; bool italic = false;
  uint32_t key = 0, keyInk = 0; bool faceInk = false, square = false;
  const char* font = nullptr; const char* fontBold = nullptr; int fontWeight = 0, fontBoldWeight = 0; bool iconItalic = false;
};
static const Theme THEMES[] = {
    {"Dark", 0x0b0d12, 0x151924, 0x2a3142, 0xeef1f7, 0x9aa3b5, 0xe4463b, 0x2b3550},
    {"Light", 0xe6e9ef, 0xf7f8fa, 0xc5ccd8, 0x1b1f27, 0x566072, 0xd2382c, 0xd9e0ec},
    {"Black", 0x000000, 0x0a0a0c, 0x26262c, 0xf2f2f4, 0x9a9aa3, 0xe4463b, 0x1c1c22},
    {"Blue", 0x0a1020, 0x101a30, 0x22345a, 0xeaf0ff, 0x9fb0d6, 0x3d8bff, 0x1c2d52},
    {"Purple", 0x110b1c, 0x1b1229, 0x372652, 0xf1ecfa, 0xb2a4cf, 0xa66bff, 0x2e2148},
    {"Red", 0x160a0b, 0x221113, 0x47242a, 0xfaeeee, 0xd0a5a8, 0xff4d4d, 0x3d1c21},
    {"Green", 0x08130d, 0x0f1f15, 0x21402c, 0xeaf8ef, 0x9fcab0, 0x3ccf6e, 0x173a24},
    {"Orange", 0x140e08, 0x21170d, 0x47331d, 0xfcf3ea, 0xd3b79c, 0xff8c2a, 0x3d2a16},
    // Retro Green: the console's own menu, near-black lit by its green glow (the accent); button icons black, the
    // face letters in its pad's four colours by place (right red, bottom green, top yellow, left blue)
    {"Retro Green", 0x030803, 0x0a1c0c, 0x000000, 0xeefbe8, 0xa4c99a, 0x8fd61f, 0x1d4a1c, 0xf0574d, 0x7ed348, 0xf2cc3d, 0x5b9dff, 1.6f, false, 0x101410, 0xb2bcb0, true, false, "Oxanium.ttf", "Oxanium.ttf", 400, 700}};
static const int THEME_COUNT = (int)(sizeof THEMES / sizeof THEMES[0]), THEME_DEFAULT = THEME_COUNT - 1;
static int themeFromSettings(const Json* name) {
  if (name && name->isStr()) for (int i = 0; i < THEME_COUNT; i++) if (name->s == THEMES[i].name) return i;
  return THEME_DEFAULT;
}
static int themeIndex = THEME_DEFAULT;
static uint32_t C_FACE[4] = {0, 0, 0, 0};  // A, B, X, Y icon colours of the theme (0: the usual)
static uint32_t C_KEY = 0, C_KEYINK = 0; static bool C_FACEINK = false;  // the theme's button icon fill and letters (0: the usual)
static float lumOf(uint32_t c) { return (0.299f * ((c >> 16) & 255) + 0.587f * ((c >> 8) & 255) + 0.114f * (c & 255)) / 255; }
// A button icon's fill and letter colours: fi 0-3 the A, B, X, Y face buttons, -1 any other (L, R, +, -, the sticks).
static gfx::Color keyFillOf(int fi, bool dim = false) {
  const uint32_t f = fi >= 0 && C_FACE[fi] && !C_FACEINK ? C_FACE[fi] : C_KEY;
  if (f) return gfx::rgb(f, dim ? 0.45f : 1.0f);
  return gfx::rgb(dim ? C_LINE : C_DIM);
}
static gfx::Color keyInkOf(int fi) {
  if (fi >= 0 && C_FACE[fi]) {
    if (C_FACEINK) return gfx::rgb(C_FACE[fi]);
    return lumOf(C_FACE[fi]) > 0.6f ? gfx::rgb(0x1e1b2a) : gfx::rgb(0xffffff);  // dark letters on a light icon, white on a dark one
  }
  return gfx::rgb(C_KEYINK ? C_KEYINK : C_PANEL);
}
// Settings -> App -> Font: the theme's own, or one in the style of the original console's menus, whatever the theme.
// scale: their letters differ in width and height; about the same room as the theme's.
struct UiFont { const char* name; const char* file; const char* bold; int weight, boldWeight; float scale; };
static const UiFont UI_FONTS[] = {
    {"Theme's own", nullptr, nullptr, 0, 0, 1},
    {"Michroma", "Michroma-Regular.ttf", nullptr, 0, 0, 0.78f},
    {"Goldman", "Goldman-Regular.ttf", "Goldman-Bold.ttf", 0, 0, 0.9f},
    {"Bruno Ace", "BrunoAce-Regular.ttf", nullptr, 0, 0, 0.85f},
    {"Audiowide", "Audiowide-Regular.ttf", nullptr, 0, 0, 0.88f},
    {"Orbitron", "Orbitron.ttf", "Orbitron.ttf", 500, 800, 0.86f},
    {"Aldrich", "Aldrich-Regular.ttf", nullptr, 0, 0, 0.92f},
    {"Electrolize", "Electrolize-Regular.ttf", nullptr, 0, 0, 0.98f},
    {"Jura", "Jura.ttf", "Jura.ttf", 600, 700, 1.0f},
    {"Sansation", "Sansation-Regular.ttf", "Sansation-Bold.ttf", 0, 0, 1.0f},
    {"Chakra Petch", "ChakraPetch-Medium.ttf", "ChakraPetch-Bold.ttf", 0, 0, 0.98f}};
static const int UI_FONT_COUNT = (int)(sizeof UI_FONTS / sizeof UI_FONTS[0]);
static int uiFont = 0;
// After them, the fonts of one's own: .ttf and .otf files in the fonts folder on the card, by file name.
static vector<string> cardFonts;
static string cardFontDir() { return string(DATA_DIR) + "/fonts/"; }
static void findCardFonts() {
  cardFonts.clear();
  if (DIR* d = opendir(cardFontDir().c_str())) {
    while (const dirent* e = readdir(d)) {
      const string n = e->d_name;
      if (n.size() < 5 || n[0] == '.') continue;
      const char* x = n.c_str() + n.size() - 4;
      if (!strcasecmp(x, ".ttf") || !strcasecmp(x, ".otf")) cardFonts.push_back(n);
    }
    closedir(d);
  }
  std::sort(cardFonts.begin(), cardFonts.end(), [](const string& a, const string& b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
  if (cardFonts.size() > 50) cardFonts.resize(50);
}
static string fontName(int i) { return i < UI_FONT_COUNT ? UI_FONTS[i].name : cardFonts[i - UI_FONT_COUNT].substr(0, cardFonts[i - UI_FONT_COUNT].size() - 4); }
static int fontCount() { return UI_FONT_COUNT + (int)cardFonts.size(); }
// The interface font: the one chosen, else the theme's own (the retro theme), else the usual one.
static void applyFonts() {
  const Theme& t = THEMES[themeIndex];
  if (uiFont >= UI_FONT_COUNT && uiFont < fontCount()) {
    // One from the card: sized so that its text takes about the room of the usual font's; a wide one (capitals only,
    // say) a little more of it, rather than letters much lower than the usual ones.
    const char* sample = "Halo: Combat Evolved, Dead or Alive 3, Settings 0123456789";
    gfx::setUiFont(nullptr, nullptr, 0, 0); gfx::setFontScale(1, false);
    auto capHeight = [] { float x0, y0, x1, y1; gfx::textInk("HEX", 40, gfx::REGULAR, x0, y0, x1, y1); return y1 - y0; };
    const float usual = gfx::textWidth(sample, 40, gfx::REGULAR), usualCap = capHeight();
    const string f = cardFontDir() + cardFonts[uiFont - UI_FONT_COUNT];
    if (gfx::setUiFont(f.c_str(), f.c_str(), 0, 0)) {
      const float w = gfx::textWidth(sample, 40, gfx::REGULAR), cap = capHeight();
      float k = w > 0 ? usual * 1.04f / w : 1;
      if (cap > 0) k = std::max(k, std::min(k * 1.15f, 0.9f * usualCap / cap));
      gfx::setFontScale(std::min(1.4f, std::max(0.5f, k)), false);
      return;
    }
  } else if (uiFont > 0) {
    const UiFont& f = UI_FONTS[uiFont];
    const string dir = "romfs:/fonts/", r = dir + f.file, b = dir + (f.bold ? f.bold : f.file);
    if (gfx::setUiFont(r.c_str(), b.c_str(), f.weight, f.boldWeight)) { gfx::setFontScale(f.scale, false); return; }
  }
  if (t.font) {
    const string dir = "romfs:/fonts/", r = dir + t.font, b = dir + (t.fontBold ? t.fontBold : t.font);
    if (gfx::setUiFont(r.c_str(), b.c_str(), t.fontWeight, t.fontBoldWeight)) { gfx::setFontScale(1, true); return; }
  }
  gfx::setUiFont(nullptr, nullptr, 0, 0); gfx::setFontScale(1, true);
}
static void applyTheme(int i) {
  themeIndex = i >= 0 && i < THEME_COUNT ? i : 0;
  const Theme& t = THEMES[themeIndex];
  gfx::borderScale = t.border; gfx::italic = t.italic; gfx::squareCorners = t.square; gfx::iconItalic = t.iconItalic; applyFonts();
  C_FACE[0] = t.faceA; C_FACE[1] = t.faceB; C_FACE[2] = t.faceX; C_FACE[3] = t.faceY;
  C_KEY = t.key; C_KEYINK = t.keyInk; C_FACEINK = t.faceInk;
  C_BG = t.bg; C_PANEL = t.panel; C_LINE = t.line; C_TEXT = t.text; C_DIM = t.dim; C_ACCENT = t.accent; C_SEL = t.sel;
}
static Color col(uint32_t c, float a = 1) { return gfx::rgb(c, a); }

static const vector<string> OFF_ON = {"Off", "On"};
static const vector<string> STATS_LEVELS = {"Off", "FPS", "Full", "Full + graph"};
static const vector<string> LIST_VIEWS = {"All", "Favourites", "Recent"};
static const int RECENT_MAX = 5;
// The core's options (front.h), in its order of values.
static const vector<string> DISPLAY_MODES = {"60 Hz", "120 Hz", "VRR"};
static const vector<string> CPU_CLOCKS = {"Normal", "Maximum"};
static const vector<string> RESOLUTIONS = {"1x (native)", "2x", "3x", "4x"};
static const vector<string> UPSCALERS = {"Smooth", "Sharp (SGSR)"};
static const vector<string> ASPECTS = {"Automatic", "4:3", "16:9", "Stretch"};
static const vector<string> AA_MODES = {"Off", "FXAA (light)", "SMAA (strong)"};
// The picture's (picture_vk.cpp)
static const vector<string> FILTER_NAMES = {"Off", "Sharp bilinear", "Scale2x", "Scale3x", "Scale4x", "CRT-Geom", "CRT-Lottes", "zfast CRT", "CRT-Easymode", "CRT-Aperture", "CRT-Royale", "LCD grid"};
static const vector<string> SCANLINES = {"Bold (240 lines)", "Fine (480 lines, for 4K)"};
static const vector<string> SIGNALS = {"RGB", "Composite", "Composite + dot crawl", "S-Video"};
static const vector<string> BOOSTS = {"Off", "Low", "Medium", "High"};
static const vector<string> CURVATURES = {"Off", "Very light", "Light", "Medium", "Strong"};
static const vector<string> CORNER_RADII = {"Off", "Very small", "Small", "Medium", "Large", "Extra large"};
static const vector<string> CORNER_SOFTNESS = {"Sharp", "Low", "Medium", "High"};
static const vector<string> VIGNETTES = {"Off", "Light", "Medium", "Strong"}, VIGNETTE_SIZES = {"Small", "Medium", "Large"};
static const vector<string> SCALES = {"Fit", "Whole lines"}, OVERSCANS = {"Off", "Medium", "Full"};
static const vector<string> TV_BORDERS = {"Off", "Charcoal Grille (flat)", "Charcoal Grille (flat night)", "Charcoal Panels (flat)", "Charcoal Panels (flat night)", "Silver Grille", "Silver Grille (flat)",
                                          "Silver Grille (night)", "Silver Grille (flat night)", "RetroArch Digital", "RetroArch Digital (night)"};
static const vector<string> MOTIONS = {"Off", "BFI (black frames)", "Framegen", "Framegen (low delay)"};
static const vector<string> REGIONS = {"Automatic (the game's)", "North America", "Japan", "Europe / Australia"};
static const vector<string> LANGUAGES = {"English", "Japanese", "German", "French", "Spanish", "Italian", "Korean", "Chinese", "Portuguese"};
// What a game can have settings of its own for ("Settings for": this game), and their names in its file.
struct GameOpt { int id; const char* key; };
static const GameOpt GAME_OPTS[] = {
    {SW2_OPT_WIDESCREEN, "widescreen"}, {SW2_OPT_PROGRESSIVE, "progressive"}, {SW2_OPT_SURROUND, "surround"},
    {SW2_OPT_WS_PATCHES, "widescreenPatches"}, {SW2_OPT_RESOLUTION, "resolution"}, {SW2_OPT_AA, "aa"},
    {SW2_OPT_UPSCALE, "upscale"}, {SW2_OPT_LANGUAGE, "language"}, {SW2_OPT_ASPECT, "aspect"},
    {SW2_OPT_FILTER, "filter"}, {SW2_OPT_SCANLINES, "scanlines"}, {SW2_OPT_SIGNAL, "signal"}, {SW2_OPT_BOOST, "boost"}, {SW2_OPT_CURVATURE, "curvature"},
    {SW2_OPT_CORNERS, "corners"}, {SW2_OPT_CORNER_SOFT, "cornerSoft"}, {SW2_OPT_VIGNETTE, "vignette"}, {SW2_OPT_VIGNETTE_SIZE, "vignetteSize"},
    {SW2_OPT_SCALE, "scale"}, {SW2_OPT_OVERSCAN, "overscan"}, {SW2_OPT_BORDER, "border"}, {SW2_OPT_MOTION, "motion"},
    {SW2_OPT_REGION, "region"}, {SW2_OPT_PAL60, "pal60"}};
static const int OPT_CHOICES[SW2_OPT_COUNT] = {3, 4, 2, 2, 2, 2, 2, 2, 4, 3, 2, 9, 4, 2, 12, 2, 4, 4, 5, 6, 4, 4, 3, 2, 3, 11, 4, 4, 2};
static const int OPT_DEFAULTS[SW2_OPT_COUNT] = {2, 0, 1, 1, 1, 0, 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1};
static_assert(std::size(OPT_CHOICES) == SW2_OPT_COUNT && std::size(OPT_DEFAULTS) == SW2_OPT_COUNT);
struct GameVals { int v[SW2_OPT_COUNT]; };

/* ---------------- State ---------------- */
static bool frontOn = false;  // attached to the device
static bool listRunning = false;  // front_run's loop has the screen
static bool showAdvanced = false;  // default: hidden (also after Reset all settings)
static const vector<string> ADVANCED_SETTINGS = {"Precompile shaders", "Background shader building", "Dolby Surround (experimental)", "In-game menu background"};
static const vector<string> ADVANCED_MENU = {"Dolby Surround (experimental)"};
// "UI size" (Settings -> App): Compact, or Normal with taller rows and larger row text (easier to tap).
static bool gameTitles = true;  // the game list shows downloaded titles instead of file names (Settings -> App -> Game names)
static bool gridView = true;  // the game list as a grid of box covers (Settings -> App -> Game list view); without the setting: grid if online
static bool artAsked = false;  // asked once whether to download box art for games without it
static int gridCols = 1, gridRowsShown = 1;
// The grid scrolls smoothly (pixels, not rows): a drag follows the finger and a flick glides on; the D-pad and
// paging slide it to the highlighted game.
static float gridScroll = 0, gridScrollTo = 0, gridFlingV = 0, gridDragV = 0;
static bool gridDragging = false;  // the grid's columns as last drawn (the D-pad moves by them)
static bool detailsPanel = true;  // the game list's box art and description panel (Settings -> App)
static bool touchControls = true;  // UI size: Normal (the default) or Compact  // the larger spacing
// The in-game on-screen Menu button (Settings -> App): 0 when the game is touched (3 s), 1 always, 2 hidden.
static int menuButtonMode = 0;
static const vector<string> MENU_BUTTON_MODES = {"When touched", "Always", "Hidden"};
static int ROW_H = 72;  // 72 at UI size Normal (the default), 40 at Compact
// Touch controls make everything to tap larger: tab rows, buttons, the scroll bar.
static const float BTN_RADIUS = 12;  // buttons and tabs: corners like the windows' (14), not pills
static float tabH() { return 48; }                          // a tab (one size, touch or not)
static float tabRowH() { return tabH() + 2; }               // the tab bar's line
static float btnH() { return 56; }                          // a button (one size, touch or not)
// Row text: larger at UI size Normal, filling the taller rows.
static float rowText() { return touchControls ? 24 : 20; }   // a row's label and value
static float rowSmall() { return touchControls ? 19 : 16; }  // secondary text in a row (time played, dates)
static float headText() { return touchControls ? 16 : 14; }  // column headings
static float barW() { return touchControls ? 14 : 8; }      // the scroll bar
// A drag scrolls the page (as on a phone), leaving the selection where it is; the next button
// press brings the view back to the selection.
static bool touchScrolled = false;
struct Hit { float x, y, w, h; std::function<void()> tap; std::function<void(int)> drag; std::function<void(float, float)> move; };  // drag: rows moved (+ down); move: follows the finger (UI units per frame)
static std::vector<Hit> hits;  // registered while drawing; the next frame's touches use them
static void addHit(float x, float y, float w, float h, std::function<void()> tap, std::function<void(int)> drag = nullptr) {
  hits.push_back(Hit{x, y, w, h, std::move(tap), std::move(drag), nullptr});
}
static void addMoveHit(float x, float y, float w, float h, std::function<void(float, float)> move) {
  hits.push_back(Hit{x, y, w, h, nullptr, nullptr, std::move(move)});
}
// The finger now (UI units): what it is on lights up while held; a tap acts on release.
static bool touchIsDown = false, touchDragging = false;
static float touchX = 0, touchY = 0, touchStartX = 0, touchStartY = 0;
static bool touchHolding(float x, float y, float w, float h) {
  auto in = [&](float px, float py) { return px >= x && px < x + w && py >= y && py < y + h; };
  return touchIsDown && !touchDragging && in(touchX, touchY) && in(touchStartX, touchStartY);
}
static u64 touchPress = 0;
static bool tapThisFrame = false;  // a tap was let go this frame (its target was already lit while held)  // buttons a tap presses for one frame (read by the menus)
static bool touchUp = false, touchDown = false;  // a tap's one-step move
static bool pauseInMenu = false;
// What shows of the game behind the in-game menu: 0 as it is, 1 dimmed, 2 blurred and dimmed. On the menu's
// Picture tab it always shows as it is, so changes there can be seen.
static int menuBackdrop = 2;
static const vector<string> MENU_BACKDROPS = {"Off", "Dimmed", "Blurred"};
static void drawMenuBackdrop() {
  if (menuBackdrop == 1) gfx::rect(0, 0, gfx::UI_W, gfx::UI_H, gfx::Color{0, 0, 0, 0.6f});
  else if (menuBackdrop == 2) gfx::blurBackdrop(0.5f);
}
static vector<string> recentGames, favourites, playHistory;
static string searchQuery;  // game list filter (X / Search), not saved
static Json lastPlayedDates = Json::object();
static const vector<string> VIB_LEVELS = {"Off", "Low", "Normal", "High"};
static const float VIB_GAIN[4] = {0.0f, 0.5f, 1.0f, 1.6f};
static int vibLevel = 2;  // index into VIB_LEVELS: Normal by default
// Settings -> App -> Updates: which GitHub releases the app updates itself from (updater, SW2UI).
// 0 Stable (full releases), 1 Preview (experimental builds too); -1: not chosen yet, follows this build.
static int updateChannel = -1;
// Settings -> App -> Check for updates at start: a quiet check at each start, and an offer once for each new
// version (updateAnnounced: the last offered). Off until chosen: the app has no public releases yet.
static int autoUpdateCheck = 0;
static string updateAnnounced;


enum RomSort { DefaultOrder, NameAsc, NameDesc, PlayedAsc, PlayedDesc, AddedAsc, AddedDesc };
static const vector<string> ROM_SORT_LABELS = {
    "Default order", "Name (A-Z)", "Name (Z-A)", "Last played (oldest first)",
    "Last played (newest first)", "Date added (oldest first)", "Date added (newest first)"
};
static const vector<int> DEFAULT_ROM_SORT_BY_VIEW = {NameAsc, NameAsc, PlayedDesc};
static vector<int> romSortByView = DEFAULT_ROM_SORT_BY_VIEW;

struct Rom { string name, dir; u64 added = 0; };
static vector<Rom> allRoms, roms;
static int selected = 0, top = 0, listView = 0, btnIndex = 0;
static string focusArea = "list";
static double exitArmed = 0;

struct Running {
  string name, path, settingsBase;  // settingsBase: <data>/settings/<game>
  bool perGame = false;
  GameVals globalVals;
};
static Running* running = nullptr;
static string mode = "browser";
static bool quitApp = false;
static bool quitGameWanted = false, restartGame = false;

// UI state
static double toastUntil = 0;
static string toastText, messageText, statsText;
static std::function<void()> messageThen;
static std::function<void()> messageNo;  // a question: its second choice, or Back
static bool messageAsk = false;
static string messageYesLabel, messageNoLabel;
static int settingsIndex = 0, settingsTop = 0;

static double nowMs() { return armTicksToNs(armGetSystemTick()) / 1e6; }
// Button mapping, per player: for each Xbox button (XBOX_BUTTONS order) the Switch input (its HidNpadButton bit)
// that presses it, or -1 for none. By place: the Xbox's A is the Switch's B. Settings -> Controls remaps it.
struct XboxButton { const char* name; uint16_t digital; int analog; int def; };
static const XboxButton XBOX_BUTTONS[16] = {
    {"A", 0, 0, 1}, {"B", 0, 1, 0}, {"X", 0, 2, 3}, {"Y", 0, 3, 2}, {"Black", 0, 4, 7}, {"White", 0, 5, 6},
    {"Left trigger", 0, 6, 8}, {"Right trigger", 0, 7, 9}, {"Left stick press", NC_PAD_LTHUMB, -1, 4}, {"Right stick press", NC_PAD_RTHUMB, -1, 5},
    {"Start", NC_PAD_START, -1, 10}, {"Back", NC_PAD_BACK, -1, 11}, {"D-pad up", NC_PAD_DPAD_UP, -1, 13}, {"D-pad down", NC_PAD_DPAD_DOWN, -1, 15},
    {"D-pad left", NC_PAD_DPAD_LEFT, -1, 12}, {"D-pad right", NC_PAD_DPAD_RIGHT, -1, 14}};
static const int PROFILE_PLAYERS = 4, PROFILE_BUTTONS = 16;  // (profiles.inc)
static int padMap[4][16];
// Per-game layouts, made from the in-game menu: a game listed here uses its own instead of padMap.
struct GamePadMap { int m[4][16]; };
static std::map<string, GamePadMap> gamePadMaps;
static void resetPadMap(int player) { for (int i = 0; i < 16; i++) padMap[player][i] = XBOX_BUTTONS[i].def; }
static bool padMapIsDefault(int player) { for (int i = 0; i < 16; i++) if (padMap[player][i] != XBOX_BUTTONS[i].def) return false; return true; }
// The Switch inputs a mapping can use: buttons (bits 0-15), each stick's four directions (16-23, as the
// system reports them past its threshold), and the Joy-Cons' SL / SR (24-27).
static const u64 MAPPABLE = 0xFFFFFFull | (0xFull << 24);
static const char* switchButtonName(int bit) {
  static const char* N[28] = {"A", "B", "X", "Y", "Left stick press", "Right stick press", "L", "R", "ZL", "ZR", "+", "-",
                              "D-pad left", "D-pad up", "D-pad right", "D-pad down",
                              "Left stick left", "Left stick up", "Left stick right", "Left stick down",
                              "Right stick left", "Right stick up", "Right stick right", "Right stick down",
                              "SL (left Joy-Con)", "SR (left Joy-Con)", "SL (right Joy-Con)", "SR (right Joy-Con)"};
  return bit >= 0 && bit < 28 ? N[bit] : "";
}
static const bool debugLog = false;  // (touch.inc: every touch in the log)
static void record(const char* fmt, ...) {
  char line[600];
  va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
  nc_log("sw2xbox-ui", "%s", line);
}

/* ---------------- Files ---------------- */
static bool readFile(const string& path, vector<uint8_t>& out, long limit = 4 * 1024 * 1024) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  if (n < 0 || n > limit) { fclose(f); return false; }
  out.resize(n);
  bool ok = n == 0 || fread(out.data(), 1, n, f) == (size_t)n;
  fclose(f);
  return ok;
}
static bool readText(const string& path, string& out) {
  vector<uint8_t> d;
  if (!readFile(path, d, 1024 * 1024)) return false;
  out.assign(d.begin(), d.end());
  return true;
}
// Writes via a temporary file and rename, so a crash never leaves half a save.
static bool writeFile(const string& path, const void* data, size_t n) {
  string tmp = path + ".tmp";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (!f) return false;
  bool ok = fwrite(data, 1, n, f) == n;
  ok = fclose(f) == 0 && ok;
  if (!ok) { remove(tmp.c_str()); return false; }
  remove(path.c_str());
  return rename(tmp.c_str(), path.c_str()) == 0;
}
static bool writeText(const string& path, const string& text) { return writeFile(path, text.data(), text.size()); }
static bool exists(const string& path) { struct stat st; return stat(path.c_str(), &st) == 0; }

static string lower(string s) { for (auto& c : s) c = tolower((unsigned char)c); return s; }
static bool hasExt(const string& n, const char* ext) { size_t l = strlen(ext); return n.size() > l && lower(n.substr(n.size() - l)) == ext; }
static bool isRomExt(const string& n) { return hasExt(n, ".iso") || hasExt(n, ".xiso"); }
static string stripNes(const string& n) {  // (the shared screens' name for it) the file name without its extension
  string s = n;
  while (isRomExt(s)) s.resize(s.rfind('.'));  // ("Game.xiso.iso": both)
  return s;
}
static string sanitize(const string& name) {
  string s = stripNes(name), out;
  for (char c : s) out += (isalnum((unsigned char)c) || c == '.' || c == '_' || c == ' ' || c == '-') ? c : '_';
  if (out.size() > 80) out.resize(80);
  return out.empty() ? "game" : out;
}
static bool contains(const vector<string>& v, const string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }
static int indexOf(const vector<string>& v, const string& s) { auto it = std::find(v.begin(), v.end(), s); return it == v.end() ? -1 : (int)(it - v.begin()); }

/* ---------------- Settings ---------------- */
// The core's options are in settings.json (video.c); the front end's own in ui.json.
static string SETTINGS() { return string(DATA_DIR) + "/ui.json"; }
static int pick(const Json* x, int n, int d) { return x && x->isNum() && x->n >= 0 && x->n < n ? (int)x->n : d; }
static bool flag(const Json* x, bool d) { return x && x->isBool() ? x->b : d; }
static GameVals gameValues() { GameVals g; for (int i = 0; i < SW2_OPT_COUNT; i++) g.v[i] = sw2_opt_get(i); return g; }
static void setGameValues(const GameVals& g) { for (const GameOpt& o : GAME_OPTS) if (sw2_opt_get(o.id) != g.v[o.id]) sw2_opt_set(o.id, g.v[o.id]); }
static void setGameValuesJson(const Json& j) {
  GameVals g = gameValues();
  for (const GameOpt& o : GAME_OPTS) g.v[o.id] = pick(j.get(o.key), OPT_CHOICES[o.id], g.v[o.id]);
  setGameValues(g);
}
static Json gameJson(const GameVals& g) {
  Json j = Json::object();
  for (const GameOpt& o : GAME_OPTS) j.set(o.key, Json::number(g.v[o.id]));
  return j;
}
static Json strings(const vector<string>& v) { Json a = Json::array(); for (auto& s : v) a.a.push_back(Json::string(s)); return a; }
static Json padMapJson(const int* m) { Json a = Json::array(); for (int i = 0; i < 16; i++) a.a.push_back(Json::number(m[i])); return a; }
static bool padMapFrom(const Json* j, int* m) {
  if (!j || !j->isArr() || j->a.size() != 16) return false;
  for (int i = 0; i < 16; i++) { const int b = j->a[i].isNum() ? (int)j->a[i].n : -1; m[i] = b >= 0 && b < 28 && (MAPPABLE >> b & 1) ? b : -1; }
  return true;
}
static Json settingsJson() {
  Json j = Json::object();
  j.set("v", Json::number(1));
  Json sorts = Json::array(); for (int sort : romSortByView) sorts.a.push_back(Json::number(sort));
  j.set("romSortByView", sorts); j.set("playHistory", strings(playHistory)); j.set("lastPlayedDates", lastPlayedDates);
  j.set("recent", strings(recentGames)); j.set("favourites", strings(favourites)); j.set("romDir", Json::string(romDir));
  j.set("advanced", Json::boolean(showAdvanced)); j.set("pauseMenu", Json::boolean(pauseInMenu)); j.set("menuBackdrop", Json::number(menuBackdrop));
  j.set("vibLevel", Json::number(vibLevel)); j.set("touch", Json::boolean(touchControls)); j.set("menuButton", Json::number(menuButtonMode));
  j.set("detailsPanel", Json::boolean(detailsPanel)); j.set("gridView", Json::boolean(gridView)); j.set("artAsked", Json::boolean(artAsked));
  j.set("gameTitles", Json::boolean(gameTitles)); j.set("themeName", Json::string(THEMES[themeIndex].name)); j.set("font", Json::string(fontName(uiFont)));
  j.set("updateChannel", Json::number(updateChannel)); j.set("autoUpdateCheck", Json::number(autoUpdateCheck)); j.set("updateAnnounced", Json::string(updateAnnounced));
  for (int pl = 0; pl < 4; pl++) j.set("padMap" + std::to_string(pl + 1), padMapJson(padMap[pl]));
  Json g = Json::object();
  for (auto& kv : gamePadMaps) { Json all = Json::array(); for (int pl = 0; pl < 4; pl++) all.a.push_back(padMapJson(kv.second.m[pl])); g.set(kv.first, all); }
  j.set("gamePadMaps", g);
  return j;
}
static void saveSettings() {
  GameVals g = gameValues();
  if (running && running->perGame) {  // the shared options as they are, the game's own in its file
    mkdir((string(DATA_DIR) + "/settings").c_str(), 0777);
    if (!writeText(running->settingsBase + ".settings.json", gameJson(g).dump())) record("game settings: save failed");
    for (const GameOpt& o : GAME_OPTS) g.v[o.id] = running->globalVals.v[o.id];
  }
  static GameVals saved; static bool have = false;
  if (!have || memcmp(&saved, &g, sizeof g)) { sw2_opt_save(g.v); saved = g; have = true; }  // (only when one changed)
  if (!writeText(SETTINGS(), settingsJson().dump())) record("settings: save failed");
}
static void stringsFrom(const Json* r, vector<string>& out, size_t most = 100000) {
  if (!r || !r->isArr()) return;
  out.clear(); for (auto& x : r->a) if (x.isStr() && out.size() < most) out.push_back(x.s);
}
static void applySettingsJson(const Json& v) {
  stringsFrom(v.get("recent"), recentGames, RECENT_MAX); stringsFrom(v.get("playHistory"), playHistory); stringsFrom(v.get("favourites"), favourites);
  romSortByView = DEFAULT_ROM_SORT_BY_VIEW;
  if (const Json* s = v.get("romSortByView"); s && s->isArr())
    for (size_t i = 0; i < std::min(s->a.size(), romSortByView.size()); i++) romSortByView[i] = pick(&s->a[i], ROM_SORT_LABELS.size(), romSortByView[i]);
  if (const Json* r = v.get("romDir")) if (r->isStr() && !r->s.empty()) romDir = r->s;
  if (const Json* d = v.get("lastPlayedDates")) if (d->type == Json::OBJ && !d->o.empty()) lastPlayedDates = *d;
  showAdvanced = flag(v.get("advanced"), showAdvanced); pauseInMenu = flag(v.get("pauseMenu"), pauseInMenu);
  menuBackdrop = pick(v.get("menuBackdrop"), MENU_BACKDROPS.size(), menuBackdrop); vibLevel = pick(v.get("vibLevel"), VIB_LEVELS.size(), vibLevel);
  touchControls = flag(v.get("touch"), touchControls); menuButtonMode = pick(v.get("menuButton"), MENU_BUTTON_MODES.size(), menuButtonMode);
  detailsPanel = flag(v.get("detailsPanel"), detailsPanel); gridView = flag(v.get("gridView"), gridView);
  artAsked = flag(v.get("artAsked"), artAsked); gameTitles = flag(v.get("gameTitles"), gameTitles);
  updateChannel = pick(v.get("updateChannel"), 2, -1); autoUpdateCheck = pick(v.get("autoUpdateCheck"), 2, 0);
  if (const Json* a = v.get("updateAnnounced")) if (a->isStr()) updateAnnounced = a->s;
  uiFont = 0;
  findCardFonts();
  if (const Json* f = v.get("font")) if (f->isStr()) for (int i = 0; i < fontCount(); i++) if (f->s == fontName(i)) uiFont = i;
  applyTheme(themeFromSettings(v.get("themeName")));
  ROW_H = touchControls ? 72 : 40;
  for (int pl = 0; pl < 4; pl++) { resetPadMap(pl); padMapFrom(v.get("padMap" + std::to_string(pl + 1)), padMap[pl]); }
  gamePadMaps.clear();
  if (const Json* g = v.get("gamePadMaps")) if (g->type == Json::OBJ)
    for (auto& kv : g->o) if (kv.second.isArr() && kv.second.a.size() == 4) {
      GamePadMap gm; bool ok = true;
      for (int pl = 0; pl < 4; pl++) ok = padMapFrom(&kv.second.a[pl], gm.m[pl]) && ok;
      if (ok) gamePadMaps[kv.first] = gm;
    }
}
static void orderRoms();
static Json defaultSettings;  // the built-in defaults, captured before the settings file is read
// Whether the console is online now (the system's own connection status; no request is made).
static bool internetConnected() {
  if (R_FAILED(nifmInitialize(NifmServiceType_User))) return false;
  NifmInternetConnectionType type; u32 strength = 0; NifmInternetConnectionStatus status;
  const bool ok = R_SUCCEEDED(nifmGetInternetConnectionStatus(&type, &strength, &status)) && status == NifmInternetConnectionStatus_Connected;
  nifmExit();
  return ok;
}
static void loadSettings() {
  findCardFonts();  // (even when no settings file exists: a first start lists them too)
  applyTheme(themeIndex);  // (even when no settings file exists)
  for (int pl = 0; pl < 4; pl++) resetPadMap(pl);
  defaultSettings = settingsJson();
  string t; Json v;
  // the game list view, when not set yet: the grid of covers if the console is online (box art can be
  // downloaded), else the list (offline players would only see empty covers)
  if (!readText(SETTINGS(), t) || !Json::parse(t, v) || v.type != Json::OBJ) { gridView = internetConnected(); return; }
  applySettingsJson(v);
}
// Settings -> Reset all settings: back to the built-in defaults (recent games, favourites, dates played and
// per-game settings files are kept).
static void resetAllSettings() {
  const vector<string> rec = recentGames, fav = favourites, history = playHistory;
  applySettingsJson(defaultSettings);
  recentGames = rec; favourites = fav; playHistory = history;
  for (int i = 0; i < SW2_OPT_COUNT; i++) sw2_opt_set(i, OPT_DEFAULTS[i]);
  orderRoms();
  saveSettings();
}

#include "romlist.inc"  // (shared: sw2ui/source)
static string PLAYTIME() { return string(DATA_DIR) + "/playtime.json"; }
static void loadPlaytime() {
  string t; Json j;
  if (readText(PLAYTIME(), t) && Json::parse(t, j) && j.type == Json::OBJ) playtime = j;
}
static double playSeconds(const string& name) { const Json* v = playtime.get(name); return v && v->isNum() ? v->n : 0; }
static string dateFormat = "%Y-%m-%d";
static std::map<string, string> lastPlayedLabels;
static void loadDateFormat() {
  u64 code = 0;
  if (R_FAILED(setInitialize())) return;
  const Result rc = setGetSystemLanguage(&code);
  setExit();
  if (R_FAILED(rc)) return;
  char language[sizeof code + 1]{};
  memcpy(language, &code, sizeof code);
  string patterns;
  if (!readText("romfs:/date-patterns.tsv", patterns)) return;
  patterns.insert(0, 1, '\n');
  for (string locale = language; !locale.empty();) {
    const string key = "\n" + locale + "\t";
    const size_t match = patterns.find(key);
    if (match != string::npos) {
      const size_t start = match + key.size();
      dateFormat = patterns.substr(start, patterns.find('\n', start) - start);
      return;
    }
    const size_t parent = locale.rfind('-');
    if (parent == string::npos) break;
    locale.resize(parent);
  }
}
static string formatLastPlayedDate(const Json* saved) {
  if (!saved) return "";
  struct tm date{};
  if (saved->isNum() && saved->n > 0 && saved->n < 253402300800.0) {
    TimeCalendarTime local{};
    TimeCalendarAdditionalInfo info{};
    if (R_SUCCEEDED(timeToCalendarTimeWithMyRule((u64)saved->n, &local, &info))) {
      date.tm_year = local.year - 1900;
      date.tm_mon = local.month - 1;
      date.tm_mday = local.day;
    } else {
      const time_t when = (time_t)saved->n;
      if (!gmtime_r(&when, &date)) return "";
    }
  } else if (saved->isStr() && saved->s.size() == 8) {
    int year, month, day;
    if (sscanf(saved->s.c_str(), "%2d/%2d/%2d", &year, &month, &day) != 3 ||
        year < 0 || month < 1 || month > 12 || day < 1 || day > 31) return "";
    date.tm_year = year + 100;  // the old UTC date stores only the year within this century
    date.tm_mon = month - 1;
    date.tm_mday = day;
  } else {
    return "";
  }
  char label[64];
  return strftime(label, sizeof label, dateFormat.c_str(), &date) ? label : "";
}
static const string& lastPlayedLabel(const string& name) {
  auto [it, inserted] = lastPlayedLabels.try_emplace(name);
  if (inserted) it->second = formatLastPlayedDate(lastPlayedDates.get(name));
  return it->second;
}
static string playLabel(const string& name) {
  double sec = playSeconds(name);
  if (sec <= 0) return "";
  if (sec < 3600) return "< 1 hour";
  int h = (int)(sec / 3600);
  return h == 1 ? "1 hour" : std::to_string(h) + " hours";
}
static void flushPlaytime(const string& name) {
  if (playAccumSec <= 0 || name.empty()) return;
  playtime.set(name, Json::number(round(playSeconds(name) + playAccumSec)));
  playAccumSec = 0;
  if (!writeText(PLAYTIME(), playtime.dump())) record("Play time save failed");
}
static u64 romAddedTime(const string& path) {
  FsFileSystem* fs = nullptr;
  char translated[FS_MAX_PATH];
  FsTimeStampRaw stamp{};
  if (fsdevTranslatePath(path.c_str(), &fs, translated) != 0 ||
      R_FAILED(fsFsGetFileTimeStampRaw(fs, translated, &stamp)) || !stamp.is_valid) return 0;
  return stamp.created;
}
// Each file's added time, read once (a file's time stamp is a slow call on a big folder).
static std::map<string, u64> addedTimes;
static u64 romAddedTimeCached(const string& path) {
  auto it = addedTimes.find(path);
  if (it == addedTimes.end()) it = addedTimes.emplace(path, romAddedTime(path)).first;
  return it->second;
}
// Games in dir and its subfolders (hidden folders skipped; at most 6 levels; from the SD card's
// root the app and system folders are left out).
static void scanGames(const string& dir, int depth, vector<Rom>& found) {
  DIR* d = opendir(dir.c_str());
  if (!d) return;
  vector<string> subdirs;
  while (struct dirent* e = readdir(d)) {
    const string n = e->d_name;
    if (n.empty() || n[0] == '.') continue;
    bool isDir = e->d_type == DT_DIR;
    if (e->d_type == DT_UNKNOWN) { struct stat st; isDir = stat((dir + "/" + n).c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
    if (isDir) subdirs.push_back(n);
    else if (isRomExt(n)) found.push_back(Rom{n, dir});
  }
  closedir(d);
  if (depth >= 6) return;
  const bool root = dir == "sdmc:" || dir == "sdmc:/";
  std::sort(subdirs.begin(), subdirs.end(), [](const string& a, const string& b) { return naturalLess(a, b); });
  for (const string& n : subdirs) {
    if (root && (lower(n) == "switch" || lower(n) == "atmosphere")) continue;
    scanGames((root ? string("sdmc:") : dir) + "/" + n, depth + 1, found);
  }
}
static void showToast(const string& t, double ms = 1800);
// The game list's footer buttons (Play, Favourite, Search, Settings, Refresh, Exit): one flashes in
// the accent colour when used -- by its button, by moving to it and pressing A, or by a tap -- and
// its action runs once the flash has shown.
static int footFlash = -1, footPending = -1;  // 0-5 the footer buttons, 6 the search field, 7 sort
static int headIndex = -1;  // the header row: -1 the current tab, then (tabs = 3) 3 the search field, 4 its clear button (while searching), 5 sort
static double footFlashUntil = 0, footActAt = 0;
// A button press flashes first, then acts; a tap acts at once (it was lit while the finger was on it).
static void pressFooter(int i) { footFlash = footPending = i; footFlashUntil = nowMs() + 140; footActAt = tapThisFrame ? 0 : footFlashUntil; }
// ---- Box art (boxart.h): found on the console, shown on a 3D box beside the game list ----
// A disc's serial as ScreenScraper has it, from its title ID: 4D530004 is "MS-004".
static string discSerial(const string& path) {
  uint32_t id = 0;
  if (!sw2_disc_title_id(path.c_str(), &id)) return "";
  const char a = (char)(id >> 24), b = (char)(id >> 16 & 255);
  if (!isalnum((unsigned char)a) || !isalnum((unsigned char)b)) return "";
  char s[16]; snprintf(s, sizeof s, "%c%c-%03u", a, b, (unsigned)(id & 0xFFFF));
  return s;
}
static boxart::System artSystem() {
  boxart::System s;
  s.softname = "SW2XBOX";
  s.ssSystemId = 32;  // ScreenScraper's system ID
  s.serialOf = [](const boxart::Game& g) { return discSerial(g.path); };
  s.dataDir = DATA_DIR;
  s.crcRange = nullptr;
  return s;
}
// This app, for the shared front end (sw2ui).
static const char* APP_NAME = "SW2XBOX";
static const char* APP_CREDITS = "Emulation: the hakuX core (GPL-3.0), with FEX's processor translator.\nRetro Green font: Oxanium by Severin Meyer (SIL Open Font Licence).\nInterface fonts: Roboto and Source Code Pro.";
static const char* ROM_HINT = "Xbox disc images (.iso or .xiso)";
static const float STAR_TOP = 0.12f;     // (below the green strip at a cover's top)
static const float GRID_ASPECT = 0.72f;  // a cover slot's width against its height (DVD cases are portrait)
#include "art.inc"  // (shared: sw2ui/source)
static bool readRom(const Rom&, vector<uint8_t>&, string& err) { err = "disc images are looked up by serial"; return false; }
static float boxDepthRatio(const string&) { return 0.075f; }  // a DVD case (about 13.5 x 19 x 1.4 cm)
static void openSearch() {
  SwkbdConfig kbd;
  if (R_FAILED(swkbdCreate(&kbd, 0))) { showToast("The keyboard could not open"); return; }
  swkbdConfigMakePresetDefault(&kbd);
  swkbdConfigSetHeaderText(&kbd, "Search games");
  swkbdConfigSetGuideText(&kbd, "Part of a game's name (empty: show all)");
  swkbdConfigSetInitialText(&kbd, searchQuery.c_str());
  swkbdConfigSetStringLenMax(&kbd, 40);
  char out[128] = "";
  const Result rc = swkbdShow(&kbd, out, sizeof out);
  swkbdClose(&kbd);
  if (R_FAILED(rc)) return;  // cancelled
  searchQuery = out;
  orderRoms();
  showToast(searchQuery.empty() ? "Showing all games" : std::to_string(roms.size()) + (roms.size() == 1 ? " game matches" : " games match"));
}
static void toggleFavourite(const string& name) {
  const bool was = contains(favourites, name);
  favourites.erase(std::remove(favourites.begin(), favourites.end(), name), favourites.end());
  if (!was) favourites.push_back(name);
  saveSettings();
  showToast(was ? "Removed from Favourites" : "Added to Favourites");
  if (listView == 1) orderRoms();
}
static bool artCheckPending = false;  // after a scan: see whether to offer the box art download (maybeAskArt)
static void scan() {
  allRoms.clear();
  // One entry per file name (the first found wins over a same-named file deeper in the tree).
  vector<Rom> found;
  scanGames(romDir, 0, found);
  std::set<string> seen;
  for (auto& r : found) if (seen.insert(lower(r.name)).second) allRoms.push_back(r);
  orderRoms();
  if (selected >= (int)roms.size()) selected = std::max(0, (int)roms.size() - 1);
  artCheckPending = true;
}

/* ---------------- The game ---------------- */
// Frame-time graph: the time between the game's own frames (a 30 fps game sits at 33.3 ms, a stutter
// is a spike), 240 frames, 2 px each, scrolling left; guide lines at 16.7 and 33.3 ms, top 50 ms.
enum { GRAPH_STEP = 2, GRAPH_FRAMES = 240, GRAPH_W = GRAPH_STEP * GRAPH_FRAMES, GRAPH_H = 40 };
static const double GRAPH_MAX_MS = 50.0;
static bool graphGuide(int r) {
  for (double g : {16.7, 33.3}) if (r == GRAPH_H - 1 - (int)lround(g / GRAPH_MAX_MS * (GRAPH_H - 2))) return true;
  return false;
}
static uint32_t graphPix[GRAPH_W * GRAPH_H];
static gfx::Image* graphImage = nullptr;
static int graphPrevY = -1;
static bool graphSkipBacklog = true;  // the next read drops game frames from before the reset
static void resetGraph() {
  graphPrevY = -1; graphSkipBacklog = true;
  for (int r = 0; r < GRAPH_H; r++) for (int x = 0; x < GRAPH_W; x++) graphPix[r * GRAPH_W + x] = graphGuide(r) ? 0x4dffffff : 0;
}
static void drawGraph(double ms) {
  int S = GRAPH_STEP;
  int y = GRAPH_H - 1 - (int)lround(std::min(ms, GRAPH_MAX_MS) / GRAPH_MAX_MS * (GRAPH_H - 2));
  int y0 = graphPrevY < 0 ? y : graphPrevY, lo = std::min(y0, y), hi = std::max(y0, y);
  for (int r = 0; r < GRAPH_H; r++) {
    uint32_t* row = graphPix + r * GRAPH_W;
    memmove(row, row + S, (GRAPH_W - S) * 4);
    // a line: the first column joins the previous point, the second holds the new value
    const uint32_t bg = graphGuide(r) ? 0x4dffffff : 0;
    row[GRAPH_W - 2] = (r >= lo && r <= hi) ? 0xff6ee26e : bg;
    row[GRAPH_W - 1] = r == y ? 0xff6ee26e : bg;
  }
  graphPrevY = y;
  if (graphImage) gfx::imageUpload(graphImage, graphPix);
}
static bool comboLatch = false;
static string appSelfPath;
// Self-update (Settings -> App): the chosen channel, or this build's own kind.
static int effectiveUpdateChannel() { return updateChannel >= 0 ? updateChannel : (strstr(APP_VERSION, "-") ? 1 : 0); }
static const char* channelName(int c) { return c == 1 ? "Preview" : "Stable"; }
static bool updateScreen = false;  // the update's boxes are showing (from the check to the end), over the game list
static string updateReturnMode = "settings";  // where the update's boxes go back to (the game list for the check at start)
static bool quietUpdateCheck = false;  // the check at start: nothing is shown unless there is a new version to offer
static void leaveUpdate() { updateScreen = false; mode = updateReturnMode; }
static string updateRowValue() {
  const updater::Status u = updater::status();
  if (u.phase == updater::CHECKING) return "Checking...";
  if (u.phase == updater::DOWNLOADING) return u.size ? "Downloading " + std::to_string((int)(u.got * 100 / u.size)) + "%" : "Downloading...";
  return "Press {A}";
}

static bool menuPaused = false;  // the game is held while the menu is open (Pause in menu)
static void pauseGame(bool on) { if (on != menuPaused) { menuPaused = on; nc_pause_set(on); } }
// The game's options, its record in the lists, and its menu, from its start on.
static bool agentRun = false;  // (a test run: a game's own settings are left out)
static void startGame(const Rom& rom) {
  running = new Running();
  running->name = rom.name; running->path = (rom.dir.empty() ? "" : rom.dir + "/") + rom.name;
  running->settingsBase = string(DATA_DIR) + "/settings/" + sanitize(rom.name);
  running->globalVals = gameValues();
  string t; Json j;
  if (!agentRun && readText(running->settingsBase + ".settings.json", t) && Json::parse(t, j) && j.type == Json::OBJ) { setGameValuesJson(j); running->perGame = true; }
  recentGames.erase(std::remove(recentGames.begin(), recentGames.end(), rom.name), recentGames.end());
  recentGames.insert(recentGames.begin(), rom.name);
  if ((int)recentGames.size() > RECENT_MAX) recentGames.resize(RECENT_MAX);
  playHistory.erase(std::remove(playHistory.begin(), playHistory.end(), rom.name), playHistory.end());
  playHistory.insert(playHistory.begin(), rom.name);
  const time_t playedAt = time(nullptr);
  if (playedAt > 0) { lastPlayedDates.set(rom.name, Json::number((double)playedAt)); lastPlayedLabels.erase(rom.name); }
  saveSettings();
  resetGraph(); statsText.clear();
  playSavedAt = nowMs(); playAccumSec = 0;
  mode = "running"; comboLatch = true;
  record("start: %s%s", rom.name.c_str(), running->perGame ? " (its own settings)" : "");
}
// The game goes on loading once its start returns (main.c boots it): black, "Loading", until its first picture.
#include "toasts.inc"  // (shared: sw2ui/source)
#include "fade.inc"  // (shared: sw2ui/source)
static void playGame(const Rom& rom) { fadeStart([rom] { startGame(rom); fadeLoading = true; }); }

/* ---------------- Input ---------------- */
static PadState* padStates[4];  // players 1-4
// An input's name as the player holds the controller: a single Joy-Con held sideways names its four
// buttons and stick directions by where they are now (its upright names would point elsewhere).
static string inputName(int bit, u32 style) {
  if (style == HidNpadStyleTag_NpadJoyLeft) {
    switch (bit) {
      case 15: return "Right button"; case 12: return "Bottom button"; case 14: return "Top button"; case 13: return "Left button";
      case 19: return "Stick right"; case 17: return "Stick left"; case 16: return "Stick down"; case 18: return "Stick up";
      case 4: return "Stick press"; case 24: return "SL"; case 25: return "SR";
    }
  } else if (style == HidNpadStyleTag_NpadJoyRight) {
    switch (bit) {
      case 2: return "Right button"; case 0: return "Bottom button"; case 3: return "Top button"; case 1: return "Left button";
      case 21: return "Stick right"; case 23: return "Stick left"; case 20: return "Stick up"; case 22: return "Stick down";
      case 5: return "Stick press"; case 26: return "SL"; case 27: return "SR";
    }
  }
  return switchButtonName(bit);
}
// The default layout for a single Joy-Con held sideways (used while a player's layout is the standard one): the
// four buttons by place, SL / SR the triggers, the stick press, its - or + Start. In XBOX_BUTTONS order.
static const int JOY_LEFT_MAP[16] = {12, 15, 13, 14, -1, -1, 24, 25, 4, -1, 11, -1, -1, -1, -1, -1};
static const int JOY_RIGHT_MAP[16] = {0, 2, 1, 3, -1, -1, 26, 27, 5, -1, 10, -1, -1, -1, -1, -1};
static NcPadState guestPad(int player, u64 held) {
  NcPadState s{};
  if (!padStates[player]) return s;
  const u32 style = padGetStyleSet(padStates[player]);
  const int* map = padMap[player];
  bool custom = !padMapIsDefault(player);
  if (running) { auto g = gamePadMaps.find(running->name); if (g != gamePadMaps.end()) { map = g->second.m[player]; custom = true; } }  // this game's own layout
  if (!custom && style == HidNpadStyleTag_NpadJoyLeft) map = JOY_LEFT_MAP;
  else if (!custom && style == HidNpadStyleTag_NpadJoyRight) map = JOY_RIGHT_MAP;
  for (int i = 0; i < 16; i++) if (map[i] >= 0 && (held & (1ull << map[i]))) {
    if (XBOX_BUTTONS[i].analog >= 0) s.analog[XBOX_BUTTONS[i].analog] = 0xff;
    else s.buttons |= XBOX_BUTTONS[i].digital;
  }
  HidAnalogStickState l = padGetStickPos(padStates[player], 0), r = padGetStickPos(padStates[player], 1);
  if (style == HidNpadStyleTag_NpadJoyLeft) { l = HidAnalogStickState{-l.y, l.x}; r = HidAnalogStickState{}; }  // held sideways: turned upright
  else if (style == HidNpadStyleTag_NpadJoyRight) { l = HidAnalogStickState{r.y, -r.x}; r = HidAnalogStickState{}; }
  auto axis = [](int v) { return (int16_t)std::max(-32767, std::min(32767, v)); };
  s.lx = axis(l.x); s.ly = axis(l.y); s.rx = axis(r.x); s.ry = axis(r.y);
  return s;
}
// In-game menu: L + R with both sticks clicked, L + R + - (this app's own from before), or on a single Joy-Con
// held sideways SL + SR + its stick press; every button still belongs to the game.
static bool menuCombo(u64 bits) {
  const u64 LR = HidNpadButton_L | HidNpadButton_R;
  for (const u64 c : {LR | HidNpadButton_StickL | HidNpadButton_StickR, LR | (u64)HidNpadButton_Minus,
                      (u64)(HidNpadButton_LeftSL | HidNpadButton_LeftSR | HidNpadButton_StickL), (u64)(HidNpadButton_RightSL | HidNpadButton_RightSR | HidNpadButton_StickR)})
    if ((bits & c) == c) return true;
  return false;
}
// A controller's buttons as the menus read them. A single Joy-Con held sideways gets the layout by
// position: its four buttons are A (right), B (bottom), X (top), Y (left), its stick moves the
// cursor, SL / SR are L / R (tabs); + / - as they are.
static u64 uiBits(PadState* p, u64 raw) {
  const u32 st = padGetStyleSet(p);
  if (st == HidNpadStyleTag_NpadJoyLeft) {
    // held sideways it is turned a quarter anticlockwise: its stick's down is right, up left, left down, right up
    u64 b = raw & ~(u64)(HidNpadButton_Up | HidNpadButton_Down | HidNpadButton_Left | HidNpadButton_Right | B_SL | B_SU | B_SR | B_SD);
    if (raw & HidNpadButton_StickLDown) b |= B_SR;
    if (raw & HidNpadButton_StickLUp) b |= B_SL;
    if (raw & HidNpadButton_StickLLeft) b |= B_SD;
    if (raw & HidNpadButton_StickLRight) b |= B_SU;
    if (raw & HidNpadButton_Down) b |= B_A;
    if (raw & HidNpadButton_Left) b |= B_B;
    if (raw & HidNpadButton_Right) b |= B_X;
    if (raw & HidNpadButton_Up) b |= B_Y;
    if (raw & HidNpadButton_LeftSL) b |= B_L;
    if (raw & HidNpadButton_LeftSR) b |= B_R;
    return b;
  }
  if (st == HidNpadStyleTag_NpadJoyRight) {
    u64 b = raw & ~(u64)(HidNpadButton_A | HidNpadButton_B | HidNpadButton_X | HidNpadButton_Y);
    if (raw & HidNpadButton_X) b |= B_A;
    if (raw & HidNpadButton_A) b |= B_B;
    if (raw & HidNpadButton_Y) b |= B_X;
    if (raw & HidNpadButton_B) b |= B_Y;
    if (raw & HidNpadButton_RightSL) b |= B_L;
    if (raw & HidNpadButton_RightSR) b |= B_R;
    // turned a quarter clockwise: its stick's up is right, down left, left up, right down (as a left stick)
    if (raw & HidNpadButton_StickRUp) b |= B_SR;
    if (raw & HidNpadButton_StickRDown) b |= B_SL;
    if (raw & HidNpadButton_StickRLeft) b |= B_SU;
    if (raw & HidNpadButton_StickRRight) b |= B_SD;
    return b;
  }
  return raw;
}
static u64 lastBits = 0;
static int heldDirs = 0;
static double repeatAt = 0;
struct Nav { u64 pressed; bool up, down; };
static Nav navEvents(u64 bits) {
  Nav ev; ev.pressed = bits & ~lastBits;
  double t = nowMs(); int out = 0;
  int dirs = (bits & (B_UP | B_SU) ? 1 : 0) | (bits & (B_DOWN | B_SD) ? 2 : 0);
  if (dirs != heldDirs) { heldDirs = dirs; repeatAt = t + 380; out |= dirs; }
  else if (dirs && t >= repeatAt) { repeatAt = t + 110; out |= dirs; }
  lastBits = bits;
  ev.up = out & 1; ev.down = out & 2;
  return ev;
}

/* ---------------- In-game menu ---------------- */
struct MenuItem {
  string label;
  std::function<void()> action;                  // plain action (A)
  std::function<vector<string>()> choices;       // option: choices, get, set, after
  std::function<int()> get;
  std::function<void(int)> set;
  std::function<void()> after;
  bool option() const { return (bool)choices; }
};
static vector<MenuItem> menuItems;
static string menuTitle;
static int menuIndex = 0, menuTop = 0;
static MenuItem act(const string& l, std::function<void()> f) { MenuItem m; m.label = l; m.action = f; return m; }
static MenuItem opt(const string& l, std::function<vector<string>()> c, std::function<int()> g, std::function<void(int)> s, std::function<void()> a = nullptr) {
  MenuItem m; m.label = l; m.choices = c; m.get = g; m.set = s; m.after = a; return m;
}
static bool settingsOnBack = false, menuOnBack = false;  // the cursor is on the tab row's Back button
static bool menuHasTabs = false;  // the main in-game menu: its categories show as tabs (L / R)
static const vector<string> MENU_CATS = {"Game", "Emulation", "Picture", "Effects", "Controls"};
static int menuCat = 0;  // menuIndex -1: the cursor is on the category tabs
static void showMenuItems(const string& title, const vector<MenuItem>& items) { menuItems = items; menuTitle = title; menuIndex = 0; menuTop = 0; menuHasTabs = false; }
static bool captureRequested = false;
static bool captureAll = false;  // (a test run's: with the menu and the stats, as shown)
static string captureName;  // set by test runs; otherwise the date and time
static void closeMenu() { if (running) { mode = "running"; pauseGame(false); } }
static void setPerGame(bool on) {
  if (on == running->perGame) return;
  if (on) { running->perGame = true; saveSettings(); showToast("Settings saved for this game"); }
  else { running->perGame = false; remove((running->settingsBase + ".settings.json").c_str()); setGameValues(running->globalVals); showToast("Using settings for all games"); }
}
static void openMenu();
static void rebuildSettings();
static void openRemap(int player, bool forGame);
static void pairControllers();
#include "menuorder.inc"  // (shared: sw2ui/source)
#include "profiles.inc"  // (shared: sw2ui/source)

// Mods and cheats: the running game's mods (their own list on the card, from the next start) and the cheats its
// enabled mods bring (at once).
static void openModsMenu() {
  vector<MenuItem> items;
  for (unsigned i = 0; i < nc_cheat_count(); i++)
    items.push_back(opt(nc_cheat_name((int)i), [] { return OFF_ON; }, [i] { return nc_cheat_on((int)i) ? 1 : 0; }, [i](int v) { nc_cheat_set((int)i, v != 0); }));
  for (unsigned i = 0; i < sw2_mods_count(); i++)
    items.push_back(opt(sw2_mods_name(i), [] { return OFF_ON; }, [i] { return sw2_mods_on(i) ? 1 : 0; },
                        [i](int v) { if (sw2_mods_on(i) != (v != 0)) sw2_mods_toggle(i); }, [] { showToast("Mods change when the game starts again (Reset)", 3000); }));
  items.push_back(act(items.empty() ? "No mods for this game. Add one" : "Add mods...", [] {
    uint32_t id = 0;
    char folder[24] = "<title ID>";
    if (running && sw2_disc_title_id(running->path.c_str(), &id)) snprintf(folder, sizeof folder, "%08X", (unsigned)id);
    showMessage(string("Copy each mod's folder (with its mod.txt) to\n\n    /switch/sw2xbox/mods/") + folder + ".<version>/\n\nthen start the game again. The version is in the folder already made for a game with mods.", [] { mode = "menu"; });
  }));
  items.push_back(act("Back", [] { openMenu(); }));
  showMenuItems("Mods & cheats", items);
}
// The running game's frame rate patches, for the in-game menu only: a game without one has no row. Off, then each
// rate. 120 needs the screen in a 120 Hz mode: in another it is shown greyed out, with why, and can't be chosen
// there; chosen before, it stays so, and is for the starts in such a mode.
static const string FPS_ROW = "Frame rate patch";
static bool fpsLooking = false;  // the row shows the 120 that can't be chosen now; what's chosen stays
static bool fpsCan(int rate) { return rate < 120 || sw2_video_can_120(false); }
static int fpsShown() {
  if (fpsLooking && (fpsCan(120) || menuIndex < 0 || menuIndex >= (int)menuItems.size() || menuItems[menuIndex].label != FPS_ROW)) fpsLooking = false;
  return fpsLooking ? 120 : sw2_mods_fps();
}
static bool fpsGrey() { return !fpsCan(fpsShown()); }
static MenuItem fpsPatchRow() {
  return opt(FPS_ROW,
             [] {
               vector<string> v{"Off"};
               for (unsigned i = 0; i < sw2_mods_fps_count(); i++) {
                 const int rate = sw2_mods_fps_rate(i);
                 v.push_back(std::to_string(rate) + (fpsCan(rate) ? " FPS" : " FPS (needs a 120 Hz display mode)"));
               }
               return v;
             },
             [] {
               const int rate = fpsShown();
               for (unsigned i = 0; i < sw2_mods_fps_count(); i++) if (sw2_mods_fps_rate(i) == rate) return (int)i + 1;
               return 0;
             },
             [](int v) {
               const int rate = v > 0 && v <= (int)sw2_mods_fps_count() ? sw2_mods_fps_rate((unsigned)v - 1) : 0;
               fpsLooking = !fpsCan(rate);
               if (!fpsLooking) sw2_mods_fps_set(rate);
             },
             [] { if (!fpsLooking) showToast("From the next start (Reset)", 3000); });
}
static void resetGameSettings() {
  showQuestion("Reset this game's settings and button mappings to the defaults?\n\nIts saves will be untouched.", "Reset", "Cancel", [] {
    if (!running) { mode = "browser"; return; }
    const string file = running->settingsBase + ".settings.json";
    if (exists(file) && remove(file.c_str()) != 0) { mode = "menu"; showToast("Could not reset game settings"); return; }
    if (running->perGame) { running->perGame = false; setGameValues(running->globalVals); }
    gamePadMaps.erase(running->name);
    if (sw2_mods_fps()) sw2_mods_fps_set(0);
    saveSettings(); openMenu();
    showToast("Game settings reset", 2500);
  }, [] { mode = "menu"; });
}
static void endGame(bool restart) {  // behind a fade; main.c then stops the guest
  closeMenu();
  fadeThen([restart] { restartGame = restart; quitGameWanted = true; });
}
// A core option's row, for the in-game menu and Settings alike. next: it takes effect when a game starts.
struct OptRow { const char* label; int id; const vector<string>* choices; bool next; };
static const OptRow OPT_ROWS[] = {
    {"Precompile shaders", SW2_OPT_PRECOMPILE, &OFF_ON, true}, {"Background shader building", SW2_OPT_ASYNC_SHADERS, &OFF_ON, true},
    {"Switch 2 CPU clock", SW2_OPT_CPU_CLOCK, &CPU_CLOCKS, false},
    {"Console language", SW2_OPT_LANGUAGE, &LANGUAGES, true}, {"Console region", SW2_OPT_REGION, &REGIONS, true}, {"PAL60 (European games)", SW2_OPT_PAL60, &OFF_ON, true},
    {"Dolby Surround (experimental)", SW2_OPT_SURROUND, &OFF_ON, true},
    {"Stats", SW2_OPT_STATS, &STATS_LEVELS, false},
    {"Display", SW2_OPT_DISPLAY, &DISPLAY_MODES, false}, {"Resolution", SW2_OPT_RESOLUTION, &RESOLUTIONS, false},
    {"Aspect", SW2_OPT_ASPECT, &ASPECTS, false}, {"Widescreen (where supported)", SW2_OPT_WIDESCREEN, &OFF_ON, true},
    {"Widescreen patches", SW2_OPT_WS_PATCHES, &OFF_ON, true}, {"480p / 720p / 1080i", SW2_OPT_PROGRESSIVE, &OFF_ON, true},
    {"Anti-aliasing", SW2_OPT_AA, &AA_MODES, false}, {"Upscaling", SW2_OPT_UPSCALE, &UPSCALERS, false},
    {"TV border", SW2_OPT_BORDER, &TV_BORDERS, false}, {"Scale", SW2_OPT_SCALE, &SCALES, false}, {"Overscan", SW2_OPT_OVERSCAN, &OVERSCANS, false},
    {"Filter", SW2_OPT_FILTER, &FILTER_NAMES, false}, {"Scanlines", SW2_OPT_SCANLINES, &SCANLINES, false}, {"Signal", SW2_OPT_SIGNAL, &SIGNALS, false},
    {"Brightness boost", SW2_OPT_BOOST, &BOOSTS, false}, {"Curvature", SW2_OPT_CURVATURE, &CURVATURES, false}, {"Corner radius", SW2_OPT_CORNERS, &CORNER_RADII, false},
    {"Corner softness", SW2_OPT_CORNER_SOFT, &CORNER_SOFTNESS, false}, {"Vignette strength", SW2_OPT_VIGNETTE, &VIGNETTES, false},
    {"Vignette size", SW2_OPT_VIGNETTE_SIZE, &VIGNETTE_SIZES, false}, {"Motion", SW2_OPT_MOTION, &MOTIONS, false}};
// CRT presets: a look made of the effects below it in one step.
struct Look { const char* name; int filter, scanlines, signal, boost, curvature, corners, soft, vignette, vignetteSize; };
static const Look LOOKS[] = {
    {"Off", 0, 0, 0, 0, 0, 0, 1, 0, 0}, {"Living-room TV", 5, 0, 0, 1, 2, 3, 1, 1, 0}, {"Living-room TV (composite)", 7, 0, 1, 1, 3, 3, 2, 1, 0},
    {"Flat TV (aperture grille)", 9, 0, 0, 1, 0, 1, 1, 0, 0}, {"Studio monitor", 10, 1, 0, 1, 0, 1, 0, 0, 0}, {"Arcade monitor", 6, 0, 0, 2, 3, 3, 1, 2, 1},
    {"Handheld LCD", 11, 0, 0, 1, 0, 0, 1, 0, 0}};
static const int LOOK_OPTS[9] = {SW2_OPT_FILTER, SW2_OPT_SCANLINES, SW2_OPT_SIGNAL, SW2_OPT_BOOST, SW2_OPT_CURVATURE, SW2_OPT_CORNERS, SW2_OPT_CORNER_SOFT, SW2_OPT_VIGNETTE, SW2_OPT_VIGNETTE_SIZE};
static int lookNow() {  // the one the effects make; past the last: none
  for (int i = 0; i < (int)std::size(LOOKS); i++) {
    const int* v = &LOOKS[i].filter; bool same = true;
    for (int j = 0; j < 9; j++) same = same && sw2_opt_get(LOOK_OPTS[j]) == v[j];
    if (same) return i;
  }
  return (int)std::size(LOOKS);
}
static vector<string> lookChoices() { vector<string> v; for (const Look& l : LOOKS) v.push_back(l.name); if (lookNow() == (int)std::size(LOOKS)) v.push_back("Custom"); return v; }
static void lookSet(int i) { if (i >= 0 && i < (int)std::size(LOOKS)) for (int j = 0; j < 9; j++) sw2_opt_set(LOOK_OPTS[j], (&LOOKS[i].filter)[j]); }
static const vector<string> EMU_ROWS = {"Precompile shaders", "Background shader building", "Switch 2 CPU clock", "Console language", "Console region", "PAL60 (European games)", "Dolby Surround (experimental)", "Stats"};
static const vector<string> EMU_ORDER = {"Settings for", "Stats", "Switch 2 CPU clock", "Precompile shaders", "Background shader building", "Console region", "PAL60 (European games)", "Console language", "Dolby Surround (experimental)"};
static const vector<string> PIC_ORDER = {"Settings for", "Display", "Frame rate patch", "Resolution", "Anti-aliasing", "Upscaling", "TV border", "Aspect", "Scale", "Overscan", "Widescreen (where supported)", "Widescreen patches", "480p / 720p / 1080i"};
static const vector<string> FX_ORDER = {"Settings for", "CRT preset", "Filter", "Scanlines", "Signal", "Brightness boost", "Curvature", "Corner radius", "Corner softness", "Vignette strength", "Vignette size", "Motion"};
static bool rowIn(const OptRow& r, int cat) { return cat == (contains(EMU_ROWS, r.label) ? 0 : contains(FX_ORDER, r.label) ? 2 : 1); }  // cat: 0 Emulation, 1 Picture, 2 Effects
static const vector<string>& rowOrder(int cat) { return cat == 0 ? EMU_ORDER : cat == 1 ? PIC_ORDER : FX_ORDER; }
// Said when Motion is turned on where it can't run now.
static void motionNote() {
  if (sw2_opt_get(SW2_OPT_MOTION)) showToast("Runs at 120 Hz while you play; off on a 60 Hz screen", 3500);
}
static bool perGameOpt(int id) { for (const GameOpt& o : GAME_OPTS) if (o.id == id) return true; return false; }
static vector<MenuItem> menuItemsFor(int cat, bool adv) {
  vector<MenuItem> items;
  auto add = [&](MenuItem m) { if (adv || !contains(ADVANCED_MENU, m.label)) items.push_back(std::move(m)); };
  auto forWhom = opt("Settings for", [] { return vector<string>{"All games", "This game"}; }, [] { return running->perGame ? 1 : 0; }, [](int v) { setPerGame(v != 0); });
  if (cat == 0) {
    add(act("Resume", [] { closeMenu(); }));
    add(act("Mods & cheats...", [] { openModsMenu(); }));
    add(act("Save screenshot", [] { closeMenu(); captureRequested = true; }));
    add(act("Reset game settings", [] { resetGameSettings(); }));
    add(act("Reset", [] { endGame(true); }));
    add(act("Quit game", [] { endGame(false); }));
    add(opt("Advanced options", [] { return vector<string>{"Hidden", "Shown"}; }, [] { return showAdvanced ? 1 : 0; }, [](int v) { showAdvanced = v != 0; },
            [] {  // the menu's own rows change: rebuild it, the cursor staying on this row
              saveSettings(); rebuildSettings(); openMenu();
              for (int i = 0; i < (int)menuItems.size(); i++) if (menuItems[i].label == "Advanced options") menuIndex = i;
            }));
  } else if (cat >= 1 && cat <= 3) {
    add(forWhom);
    if (cat == 3) add(opt("CRT preset", lookChoices, lookNow, lookSet, saveSettings));
    if (cat == 2 && sw2_mods_fps_count()) add(fpsPatchRow());
    for (const OptRow& r : OPT_ROWS) if (rowIn(r, cat - 1)) {
      const int id = r.id; const bool next = r.next; const vector<string>* ch = r.choices;
      add(opt(r.label, [ch] { return *ch; }, [id] { return sw2_opt_get(id); }, [id](int v) { sw2_opt_set(id, v); },
              [id, next, ch] {
                saveSettings();
                if (id == SW2_OPT_STATS) resetGraph();
                if (id == SW2_OPT_MOTION) motionNote();
                if (id == SW2_OPT_RESOLUTION && menuPaused) showToast("Resolution " + (*ch)[sw2_opt_get(id)] + " as soon as the game goes on", 2500);
                if (next) showToast((*ch)[sw2_opt_get(id)] + (perGameOpt(id) && running->perGame ? " for this game" : " for all games") + " from the next start", 3000);
              }));
    }
    orderMenuItems(items, rowOrder(cat - 1));
  } else {  // Controls: a layout made here is this game's own
    for (int pl = 0; pl < 4; pl++) add(act("Player " + std::to_string(pl + 1) + " buttons", [pl] { openRemap(pl, true); }));
    add(act("Pair controllers", [] { pairControllers(); }));
    add(opt("Vibration", [] { return VIB_LEVELS; }, [] { return vibLevel; }, [](int v) { vibLevel = v; }, saveSettings));
    add(opt("Controller profile", [] { return controllerProfileNames(); }, [] { return controllerProfile; }, [](int v) { controllerProfile = v; profileDeleteArmed = false; }));
    add(act("Apply controller profile", [] { applyControllerProfile(true); }));
    add(act("Save controller profile", [] { saveControllerProfile(true); }));
    add(act("Reset buttons to standard", [] {  // a second A within 4 s confirms
      static double armedUntil = 0;
      if (nowMs() > armedUntil) { armedUntil = nowMs() + 4000; showToast("Press {A} again to put every player's buttons back to standard", 4000); return; }
      armedUntil = 0; gamePadMaps.erase(running->name); for (int pl = 0; pl < 4; pl++) resetPadMap(pl); saveSettings();
      showToast("Every player's buttons are back to standard (single Joy-Cons: their own default)", 3500); openMenu();
    }));
  }
  return items;
}
// The fixed number of rows the tabbed menu is sized for: its largest category with every
// advanced row shown, so switching category or showing / hiding advanced never resizes it.
static int menuFixedRows() {
  static int rows = 0;
  if (!rows) for (int c = 0; c < (int)MENU_CATS.size(); c++) rows = std::max(rows, (int)menuItemsFor(c, true).size());
  return rows;
}
static void openMenu() {
  showMenuItems(stripNes(running->name), menuItemsFor(menuCat, showAdvanced));
  menuTitle = displayName(running->name);
  menuHasTabs = true; menuOnBack = false;
  mode = "menu";
  pauseGame(pauseInMenu);
}
// A value that does nothing now: the widescreen patches need the console set to widescreen, PAL60 a console that can be a PAL one.
static bool unavailableSetting(const string& label) {
  const bool border = sw2_opt_get(SW2_OPT_BORDER) != 0;  // (a TV border has its own shape, and its own place for the picture)
  const int filter = sw2_opt_get(SW2_OPT_FILTER);
  if (label == "Widescreen patches") return !sw2_opt_get(SW2_OPT_WIDESCREEN);
  if (label == "PAL60 (European games)") return sw2_opt_get(SW2_OPT_REGION) == 1 || sw2_opt_get(SW2_OPT_REGION) == 2;
  if (label == "Scale" || label == "Curvature" || label == "Corner radius" || label == "Vignette strength") return border;
  if (label == "Corner softness") return border || !sw2_opt_get(SW2_OPT_CORNERS);
  if (label == "Vignette size") return border || !sw2_opt_get(SW2_OPT_VIGNETTE);
  if (label == "Scanlines") return filter < 5 || filter > 10;
  if (label == "Upscaling") return filter != 0;
  if (label == "Anti-aliasing") return sw2_opt_get(SW2_OPT_SIGNAL) != 0;
  return false;
}
// Picture options which visibly change the game at once: a small bar under it instead of the menu.
static bool opensCycleMenu(const MenuItem& item) {
  return menuHasTabs && item.option() && ((menuCat == 3 && item.label != "Settings for" && item.label != "Motion") ||
         (menuCat == 2 && contains({"Aspect", "Anti-aliasing", "Upscaling", "TV border", "Scale", "Overscan"}, item.label)));
}
static void cycleMenuOption(int dir) {
  MenuItem& o = menuItems[menuIndex];
  if (!o.option() || unavailableSetting(o.label)) return;
  int n = (int)o.choices().size();
  o.set((o.get() + dir + n) % n);
  auto after = o.after;  // a copy: it may rebuild the menu (Advanced options), freeing o
  if (after) after();
}


/* ---------------- ROM folder picker ---------------- */
static string pickPath;
static vector<string> pickDirs;
static int pickSel = 0, pickTop = 0, pickGames = 0;
static string parentDir(const string& p) {
  size_t k = p.find_last_of('/');
  if (k == string::npos || k <= 5) return "sdmc:/";
  return p.substr(0, k);
}
static void pickLoad(const string& path) {
  pickPath = path; pickDirs.clear(); pickSel = 0; pickTop = 0; pickGames = 0;
  string open = path == "sdmc:" ? "sdmc:/" : path;
  if (DIR* d = opendir(open.c_str())) {
    while (struct dirent* e = readdir(d)) {
      string n = e->d_name;
      if (n.empty() || n[0] == '.') continue;
      if (e->d_type == DT_DIR) pickDirs.push_back(n);
      else if (isRomExt(n)) pickGames++;
    }
    closedir(d);
  }
  std::sort(pickDirs.begin(), pickDirs.end(), [](const string& a, const string& b) { return naturalLess(a, b); });
}
static bool pickAtRoot() { return pickPath == "sdmc:/" || pickPath == "sdmc:"; }
// Rows: "Use this folder", then ".." (unless at the root), then subfolders.
static int pickRows() { return 1 + (pickAtRoot() ? 0 : 1) + (int)pickDirs.size(); }
static void openFolderPicker() {
  struct stat st;
  pickLoad(stat(romDir.c_str(), &st) == 0 ? romDir : "sdmc:/");
  mode = "folders";
}

/* ---------------- Button remapping ---------------- */
// One Xbox button at a time: the player presses the Switch button they want on their controller, or
// waits REMAP_WAIT_MS to leave it unmapped; then Save / Start again / Cancel.
static const double REMAP_WAIT_MS = 4000;
static int remapWho = 0, remapStep = 0, remapPick = 0, remapNew[16];
static bool remapForGame = false;  // opened from the in-game menu: saves this game's own layout, returns to the menu
static double remapDeadline = 0;
static bool remapWaitRelease = true;
static void openRemap(int player, bool forGame) {
  remapForGame = forGame && running;
  remapWho = player; remapStep = 0; remapPick = 0; remapWaitRelease = true;
  for (int i = 0; i < 16; i++) remapNew[i] = -1;
  remapDeadline = nowMs() + REMAP_WAIT_MS;
  mode = "remap";
}
static bool padConnected(int player) { return padStates[player] && padIsConnected(padStates[player]); }
// Joy-Cons: together (two detached Joy-Cons are one controller) or separate (each one its own
// controller, held sideways: the first is player 1, the next player 2). Joy-Cons attached to the
// console stay one controller. (The system's controller screen can't be opened from hbmenu here.)
// The Switch's own controller screen (connect / change grip and order, single Joy-Cons sideways).
// From hbmenu the plain call is refused; the system variant opens it.
static void pairControllers() {
  HidLaControllerSupportArg arg; hidLaCreateControllerSupportArg(&arg);
  arg.hdr.player_count_min = 0; arg.hdr.player_count_max = 4;  // every controller shows
  HidLaControllerSupportResultInfo info{};
  Result rc = hidLaShowControllerSupport(&info, &arg), rc2 = 0;
  const bool triedSystem = R_FAILED(rc);
  if (triedSystem) rc2 = hidLaShowControllerSupportForSystem(&info, &arg, false);
  record("controllers: support applet rc 0x%x, system variant rc 0x%x, players %d", rc, rc2, (int)info.player_count);
  char msg[160];
  if (R_SUCCEEDED(rc) || (triedSystem && R_SUCCEEDED(rc2))) snprintf(msg, sizeof msg, "Controllers updated");
  else snprintf(msg, sizeof msg, "The controller screen could not open (0x%x / 0x%x)", rc, rc2);
  showToast(msg, 6000);
}

/* ---------------- Settings screen ---------------- */
static bool resetMapArmed = false, resetArmed = false;
static void openCredits();  // (credits.inc)
static bool settingsByA = false;  // the row's action came from A (not left/right): for rows that do something
struct SettingItem { string label; std::function<vector<string>()> choices; std::function<int()> get; std::function<void(int)> set; };
static vector<SettingItem> SETTINGS_ITEMS;
// Settings come in categories, cycled with L / R like the game list's tabs.
static const vector<string> SETTINGS_CATS = {"Emulation", "Picture", "Effects", "Controls", "Library", "App"};
static int settingsCat = 0;  // settingsIndex -1: the cursor is on the category tabs
static SettingItem pressRow(const string& label, std::function<void()> f, std::function<string()> value = [] { return string("Press {A}"); }) {
  return {label, [value] { return vector<string>{value()}; }, [] { return 0; }, [f](int) { if (settingsByA) f(); }};
}
static SettingItem flagRow(const string& label, bool* b, std::function<void()> after = nullptr) {
  return {label, [] { return OFF_ON; }, [b] { return *b ? 1 : 0; }, [b, after](int v) { *b = v != 0; if (after) after(); }};
}
static vector<SettingItem> settingsFor(int cat, bool adv) {
  vector<SettingItem> items;
  auto add = [&](SettingItem s) { if (adv || !contains(ADVANCED_SETTINGS, s.label)) items.push_back(std::move(s)); };
  if (cat <= 2) {
    if (cat == 2) add({"CRT preset", lookChoices, lookNow, lookSet});
    for (const OptRow& r : OPT_ROWS) if (rowIn(r, cat)) {
      const int id = r.id; const vector<string>* ch = r.choices;
      add({r.label, [ch] { return *ch; }, [id] { return sw2_opt_get(id); }, [id](int v) { sw2_opt_set(id, v); }});
    }
    orderMenuItems(items, rowOrder(cat));
  } else if (cat == 3) {
    for (int pl = 0; pl < 4; pl++) add(pressRow("Player " + std::to_string(pl + 1) + " buttons", [pl] { openRemap(pl, false); },
                                                [pl] { return string(padMapIsDefault(pl) ? "Standard - {A} to remap" : "Custom - {A} to remap"); }));
    add(pressRow("Pair controllers", [] { pairControllers(); }));
    add({"Vibration", [] { return VIB_LEVELS; }, [] { return vibLevel; }, [](int v) { vibLevel = v; }});
    add({"Controller profile", [] { return controllerProfileNames(); }, [] { return controllerProfile; }, [](int v) { controllerProfile = v; profileDeleteArmed = false; }});
    add(pressRow("Apply controller profile", [] { applyControllerProfile(false); }));
    add(pressRow("Save controller profile", [] { saveControllerProfile(false); }));
    add(pressRow("Delete controller profile", [] { deleteControllerProfile(); }));
    add(pressRow("Reset button mapping", [] {
      if (!resetMapArmed) { resetMapArmed = true; return; }
      resetMapArmed = false; for (int pl = 0; pl < 4; pl++) resetPadMap(pl); saveSettings(); showToast("All players back on the standard layout", 2500);
    }, [] { return string(resetMapArmed ? "Press {A} again to confirm" : "Press {A}"); }));
  } else if (cat == 4) {
    add({"Game list view", [] { return vector<string>{"List", "Grid"}; }, [] { return gridView ? 1 : 0; }, [](int v) { gridView = v == 1; }});
    add(flagRow("Game details panel", &detailsPanel));
    add({"Game names", [] { return vector<string>{"Title", "File name"}; }, [] { return gameTitles ? 0 : 1; }, [](int v) { gameTitles = v == 0; orderRoms(); }});
    add(pressRow("Download missing box art and descriptions", [] { if (!boxart::status().running) startBoxArt(false); },
                 [] { return boxart::status().running && boxArtRow == 0 ? boxArtProgress() : string("Press {A}"); }));
    add(pressRow("Download all box art and descriptions", [] { if (!boxart::status().running) startBoxArt(true); },
                 [] { return boxart::status().running && boxArtRow == 1 ? boxArtProgress() : string("Press {A}"); }));
    add({"ROM folder", [] { return vector<string>{romDir.rfind("sdmc:", 0) == 0 ? romDir.substr(5) : romDir}; }, [] { return 0; }, [](int) { openFolderPicker(); }});
  } else {
    add({"Theme", [] { vector<string> v; for (const Theme& t : THEMES) v.push_back(t.name); return v; }, [] { return themeIndex; }, [](int v) { applyTheme(v); }});
    add({"Font", [] { vector<string> v; for (int i = 0; i < fontCount(); i++) v.push_back(fontName(i)); return v; }, [] { return uiFont; }, [](int v) { uiFont = v; applyFonts(); }});
    add({"UI size", [] { return vector<string>{"Compact", "Normal"}; }, [] { return touchControls ? 1 : 0; }, [](int v) { touchControls = v != 0; ROW_H = touchControls ? 72 : 40; }});
    add({"On-screen Menu button", [] { return MENU_BUTTON_MODES; }, [] { return menuButtonMode; }, [](int v) { menuButtonMode = v; }});
    add(flagRow("Pause in menu", &pauseInMenu));
    add({"In-game menu background", [] { return MENU_BACKDROPS; }, [] { return menuBackdrop; }, [](int v) { menuBackdrop = v; }});
    add({"Advanced options", [] { return vector<string>{"Hidden", "Shown"}; }, [] { return showAdvanced ? 1 : 0; }, [](int v) { showAdvanced = v != 0; rebuildSettings(); }});
    add({"Reset all settings", [] { return vector<string>{"Press {A}", "Press {A} again to confirm"}; }, [] { return resetArmed ? 1 : 0; },
         [](int) { if (!settingsByA) return; if (!resetArmed) { resetArmed = true; return; }
                   resetArmed = false; resetAllSettings(); rebuildSettings(); settingsIndex = 0; settingsTop = 0; showToast("All settings reset to defaults"); }});
    add(pressRow("Licences & credits", [] { openCredits(); }));
    add({"Check for updates at start", [] { return OFF_ON; }, [] { return autoUpdateCheck; }, [](int v) { autoUpdateCheck = v; }});
    add({"Updates", [] { return vector<string>{"Stable", "Preview"}; }, [] { return effectiveUpdateChannel(); },
         [](int v) { updateChannel = v; showToast(v == 1 ? "Preview: new features as soon as they are ready; less tested" : "Stable: tested versions only", 3500); }});
    add(pressRow("Check for updates", [] { if (updater::check((updater::Channel)effectiveUpdateChannel())) { quietUpdateCheck = false; updateReturnMode = "settings"; updateScreen = true; mode = "updating"; } },
                 [] { return updateRowValue(); }));
    add({"Version", [] { return vector<string>{"v" APP_VERSION}; }, [] { return 0; }, nullptr});  // shown, not changeable
  }
  return items;
}
static void rebuildSettings() {
  SETTINGS_ITEMS = settingsFor(settingsCat, showAdvanced);
  if (settingsIndex > (int)SETTINGS_ITEMS.size()) settingsIndex = (int)SETTINGS_ITEMS.size();
}
// The fixed number of rows Settings is sized for: its largest category with every advanced row
// shown, plus Back, so switching category or showing / hiding advanced never resizes it.
static int settingsFixedRows() {
  static int rows = 0;
  if (!rows) for (int c = 0; c < (int)SETTINGS_CATS.size(); c++) rows = std::max(rows, (int)settingsFor(c, true).size() + 1);
  return rows;
}

#include "widgets.inc"  // (shared: sw2ui/source)
// "Loading", over the black while a game loads, in the logo's lettering: it fades in, then a dot every third of a
// second, the three held for two thirds, then none again; once the game is ready it fades out before the game fades
// in. Drawn by the main loop, or by gfx's presenter while this thread is held up.
static const double LOADING_FADE_MS = 200;
static double loadingShownAt = 0, loadingOutAt = 0;
static bool loadingWanted() { return fadeShown >= 1 && (fadeLoading || (running && fadeInStart < 0)); }
static void drawLoadingText() {
  static const char* const LOADING[] = {"Loading", "Loading.", "Loading..", "Loading...", "Loading..."};
  const double now = nowMs();
  if (!loadingShownAt) loadingShownAt = now;
  const bool it = gfx::italic; gfx::italic = true;
  const uint32_t c = C_TEXT;  // (a theme's dark text, as Light's, would not show on black: the dark themes' instead)
  const bool dark = ((c >> 16 & 255) * 299 + (c >> 8 & 255) * 587 + (c & 255) * 114) / 1000 < 128;
  const double in = now - loadingShownAt, dots = in - LOADING_FADE_MS;
  const float a = (float)(std::min(1.0, in / LOADING_FADE_MS) * (loadingOutAt ? std::max(0.0, 1 - (now - loadingOutAt) / LOADING_FADE_MS) : 1.0));
  textMid(LOADING[dots < 0 ? 0 : (int)(dots / (1000.0 / 3)) % 5], SCREEN_MARGIN * 2, gfx::UI_H - SCREEN_MARGIN * 2 - 40, 40, 26, col(dark ? THEMES[0].text : c, a), gfx::BOLD);
  gfx::italic = it;
}
static void loadingDone() { loadingShownAt = loadingOutAt = 0; }
// The shaders being compiled for the game, under its loading screen: a thin bar and how many.
static void drawPrecompileBar() {
  uint32_t done = 0, total = 0;
  sw2_video_precompile(&done, &total);
  if (!total || fadeShown < 1) return;
  const float w = 420, h = 6, x = gfx::UI_W - SCREEN_MARGIN * 2 - w, y = gfx::UI_H - SCREEN_MARGIN * 2 - h;
  char t[64]; snprintf(t, sizeof t, "Preparing shaders: %u of %u", (unsigned)std::min(done, total), (unsigned)total);
  gfx::text(t, x + w - gfx::textWidth(t, 17), y - 30, 17, gfx::rgb(0xb8c0b4));
  gfx::rect(x, y, w, h, gfx::rgb(0x2a302a), h / 2);
  gfx::rect(x, y, std::max(h, w * std::min(done, total) / total), h, col(C_ACCENT), h / 2);
}
#include "artpanel.inc"  // (shared: sw2ui/source)
#include "browser.inc"  // (shared: sw2ui/source)
#define SET_ROW_H ROW_H  // as the game list's rows (live: follows Larger spacing for touch)
static void drawFolderPicker() {
  const float winW = 960, padX = 20, padY = 18, rowH = touchControls ? 72 : 34;
  int total = pickRows();
  int vis = std::max(5, std::min(total, (int)((gfx::UI_H * 0.9 - 36 - 50 - 40 - 14) / rowH)));
  if (!touchScrolled) {
    if (pickSel < pickTop) pickTop = pickSel;
    if (pickSel >= pickTop + vis) pickTop = pickSel - vis + 1;
  }
  pickTop = std::max(0, std::min(std::max(0, total - vis), pickTop));
  bool scroll = total > vis;
  float listW = winW - 2 * padX - (scroll ? 16 : 0), listH = vis * rowH + 12;
  float winH = padY * 2 + 34 + 12 + 30 + listH;
  float x = (gfx::UI_W - winW) / 2, y = roundf((gfx::UI_H - winH) / 2);
  gfx::rect(x, y, winW, winH, col(C_PANEL), 14, 1, col(C_LINE));
  addHit(0, 0, gfx::UI_W, gfx::UI_H, [] { touchPress |= B_B; });  // outside: cancel
  addHit(x, y, winW, winH, [] {});
  float cx = x + padX, cy = y + padY;
  panelHeader(cx, cy, "ROM folder", "{A}: open   {B}: cancel");
  cy += 34 + 12;
  string shown = pickPath.rfind("sdmc:", 0) == 0 ? pickPath.substr(5) : pickPath;
  if (shown.empty()) shown = "/";
  string note = std::to_string(pickGames) + (pickGames == 1 ? " game here" : " games here");
  textMid(gfx::ellipsize(shown, winW - 2 * padX - 200, 18, gfx::MONO), cx + 4, cy, 26, 18, col(C_TEXT), gfx::MONO);
  textMid(note, cx + winW - 2 * padX - gfx::textWidth(note, 16) - 4, cy, 26, 16, col(C_DIM));
  cy += 30;
  gfx::rect(cx, cy, listW, listH, col(C_BG), 10, 1, col(C_LINE));
  for (int k = 0; k < vis && pickTop + k < total; k++) {
    int i = pickTop + k;
    bool active = i == pickSel || touchHolding(cx + 6, cy + 6 + k * rowH, listW - 12, rowH);
    float rx = cx + 6, ry = cy + 6 + k * rowH, rw = listW - 12;
    if (active) { gfx::rect(rx, ry, rw, rowH, col(C_SEL), 6); gfx::rect(rx, ry, 4, rowH, col(C_ACCENT), 2); }
    addHit(rx, ry, rw, rowH, [i] { if (pickSel == i) touchPress |= B_A; else pickSel = i; });
    string label; Color c = col(C_TEXT);
    int up = pickAtRoot() ? 0 : 1;
    if (i == 0) { label = "Use this folder"; c = col(C_ACCENT); }
    else if (up && i == 1) label = ".. (up one level)";
    else label = pickDirs[i - 1 - up] + "/";
    textMid(gfx::ellipsize(label, rw - 32, touchControls ? 22 : 18), rx + 16, ry, rowH, touchControls ? 22 : 18, c, i == 0 ? gfx::BOLD : gfx::REGULAR);
  }
  addHit(cx, cy, listW, listH, nullptr, [total, vis](int rows) { pickTop = std::max(0, std::min(std::max(0, total - vis), pickTop + rows)); touchScrolled = true; });
  scrollbar(cx + listW + 8 - (barW() - 8) / 2, cy, listH, total, vis, pickTop, &pickTop);
}
static void drawRemap() {
  const float winW = 640, padX = 20, padY = 18, innerW = winW - 2 * padX, rowH = 34;
  const bool done = remapStep >= 16, connected = padConnected(remapWho);
  const float listH = 16 * rowH + 12;
  const float winH = padY * 2 + 34 + 12 + 30 + listH + 12 + btnH();
  const float x = (gfx::UI_W - winW) / 2, y = roundf((gfx::UI_H - winH) / 2);
  gfx::rect(x, y, winW, winH, col(C_PANEL), 14, 1, col(C_LINE));
  float cx = x + padX, cy = y + padY;
  panelHeader(cx, cy, "Player " + std::to_string(remapWho + 1) + " buttons", remapForGame ? "for this game" : "for all games");
  cy += 34 + 12;
  string hint;
  if (!connected) addHit(0, 0, gfx::UI_W, gfx::UI_H, [] { touchPress |= B_B; });
  if (!connected) hint = "No controller for player " + std::to_string(remapWho + 1) + " (connect one with Pair controllers). {B}: back";
  else if (!done && remapWaitRelease) hint = "Let go of all buttons...";
  else if (!done) hint = "Press the button for " + string(XBOX_BUTTONS[remapStep].name) + ", or wait " +
                         std::to_string(std::max(1, (int)ceil((remapDeadline - nowMs()) / 1000))) + " s to leave it unmapped";
  else hint = "Save this layout?";
  textMid(gfx::ellipsize(hint, innerW, 18), cx, cy, 26, 18, col(C_TEXT));
  cy += 30;
  gfx::rect(cx, cy, innerW, listH, col(C_BG), 10, 1, col(C_LINE));
  for (int i = 0; i < 16; i++) {
    const float rx = cx + 6, ry = cy + 6 + i * rowH, rw = innerW - 12;
    const bool current = connected && !done && i == remapStep;
    if (current) { gfx::rect(rx, ry, rw, rowH, col(C_SEL), 6); gfx::rect(rx, ry, 4, rowH, col(C_ACCENT), 2); }
    textMid(XBOX_BUTTONS[i].name, rx + 16, ry, rowH, 18, col(C_TEXT));
    const u32 style = connected ? padGetStyleSet(padStates[remapWho]) : 0;
    string v = i < remapStep ? (remapNew[i] >= 0 ? inputName(remapNew[i], style) : "Not mapped") : current ? "..." : "";
    if (!v.empty()) { float w = gfx::textWidth(v, 18); textMid(v, rx + rw - 12 - w, ry, rowH, 18, col(i < remapStep && remapNew[i] < 0 ? C_DIM : C_TEXT)); }
  }
  cy += listH + 12;
  static const char* OPTS[3] = {"Save", "Start again", "Cancel"};
  const float bw = (innerW - 20) / 3;
  for (int i = 0; i < 3; i++) {
    const bool on = (done && i == remapPick) || (done && touchHolding(cx + i * (bw + 10), cy - 6, bw, btnH() + 12));
    const float bx = cx + i * (bw + 10);
    if (done) addHit(bx, cy - 6, bw, btnH() + 12, [i] { remapPick = i; touchPress |= B_A; });
    gfx::rect(bx, cy, bw, btnH(), col(on ? C_SEL : C_BG), BTN_RADIUS, 1, col(on ? C_ACCENT : C_LINE));
    const float tw = gfx::textWidth(OPTS[i], BTN_TEXT);
    textMid(OPTS[i], bx + (bw - tw) / 2, cy, btnH(), BTN_TEXT, col(done ? C_TEXT : C_DIM));
  }
}
// (its value boxes here: dimmed for a row that does nothing now, as in the in-game menu)
static float settingValueBox(const string& label, const string& t, float xr, float y, float h, float size, bool active) {
  const float opacity = gfx::opacity;
  if (unavailableSetting(label)) gfx::opacity *= 0.4f;
  const float w = valueBox(t, xr, y, h, size, active);
  gfx::opacity = opacity; return w;
}
#define valueBox(...) settingValueBox(SETTINGS_ITEMS[i].label, __VA_ARGS__)
#include "settingsdraw.inc"  // (shared: sw2ui/source)
#undef valueBox
#include "credits.inc"  // (shared: sw2ui/source)
static void drawStatsBar() {
  const int level = sw2_opt_get(SW2_OPT_STATS);
  if (level <= 0 || !running || statsText.empty()) return;
  vector<string> lines; for (size_t p = 0; p <= statsText.size();) { size_t e = statsText.find('\n', p); if (e == string::npos) e = statsText.size(); lines.push_back(statsText.substr(p, e - p)); p = e + 1; }
  const float size = level == 1 ? 18 : 15, lh = roundf(size * LH) + 2, graph = level == 3 ? GRAPH_H + 8 : 0;
  float w = level == 3 ? GRAPH_W : 0; for (auto& l : lines) w = std::max(w, gfx::textWidth(l, size, gfx::MONO));
  const float h = lines.size() * lh + graph + 10;
  gfx::rect(16, 12, w + 20, h, gfx::Color{0, 0, 0, 0.6f}, 6);
  for (size_t i = 0; i < lines.size(); i++) textMid(lines[i], 26, 16 + i * lh, lh, size, gfx::rgb(0x9dfc9d), gfx::MONO);
  if (level == 3 && graphImage) gfx::imageDraw(graphImage, 26, 16 + lines.size() * lh + 6, GRAPH_W, GRAPH_H);
}
// Over the game: the stats and the on-screen Menu button (the picture itself is the presenter's).
// The TV border round the picture (picture_vk places the picture in its opening): read and made to the window's
// size on a thread of its own, the border before it staying until then.
static gfx::Image* borderImage = nullptr;
static int borderShown = 0, borderLoading = 0; static uint32_t borderW = 0;  // the picture's number; the window it was made for
static Thread borderThread; static std::atomic<bool> borderDone{false}; static vector<uint32_t> borderPixels; static int borderPxW = 0, borderPxH = 0;
static void borderWorker(void* half) {
  char path[64]; snprintf(path, sizeof path, "romfs:/tv-borders/%02d.png", borderLoading);
  int w = 0, h = 0, n = 0;
  unsigned char* px = stbi_load(path, &w, &h, &n, 4);
  borderPixels.clear();
  if (px) {
    const int k = half ? 2 : 1;  // the files are 3840 x 2160; averaged by coverage for 1080p, so the opening's edge has no fringe
    borderPxW = w / k; borderPxH = h / k;
    borderPixels.resize((size_t)borderPxW * borderPxH);
    if (k == 1) memcpy(borderPixels.data(), px, (size_t)w * h * 4);
    else for (int y = 0; y < borderPxH; y++) for (int x = 0; x < borderPxW; x++) {
      unsigned a = 0, c[3] = {};
      for (int i = 0; i < 4; i++) { const unsigned char* q = px + ((size_t)(y * 2 + i / 2) * w + x * 2 + i % 2) * 4; a += q[3]; for (int j = 0; j < 3; j++) c[j] += q[j] * q[3]; }
      if (a) for (unsigned& v : c) v = (v + a / 2) / a;
      borderPixels[(size_t)y * borderPxW + x] = c[0] | c[1] << 8 | c[2] << 16 | (a + 2) / 4 << 24;
    }
    stbi_image_free(px);
  }
  borderDone = true;
}
static void borderJoin() { if (borderLoading) { threadWaitForExit(&borderThread); threadClose(&borderThread); borderLoading = 0; } }
static void borderStop() { borderJoin(); if (borderImage) gfx::imageDestroy(borderImage); borderImage = nullptr; borderShown = 0; borderPixels = {}; }
static void drawTvBorder() {
  uint32_t w = 0, h = 0; bool copy;
  sw2_video_ui_target(&w, &h, &copy);
  const int want = picture::borderFile(sw2_opt_get(SW2_OPT_BORDER));
  if (borderLoading && borderDone) {
    const int got = borderLoading;
    borderJoin();
    if (borderImage) gfx::imageDestroy(borderImage);
    borderImage = nullptr; borderShown = got;
    if (!borderPixels.empty()) { borderImage = gfx::imageCreate(borderPxW, borderPxH); gfx::imageUpload(borderImage, borderPixels.data()); }
    else record("TV border %d: not read", got);
    borderPixels = {};
  }
  if (!want) { if (!borderLoading) borderStop(); return; }
  if (!borderLoading && (want != borderShown || w != borderW)) {
    borderDone = false; borderLoading = want; borderW = w;
    if (R_FAILED(threadCreate(&borderThread, borderWorker, w <= 1920 ? &borderW : nullptr, nullptr, 512 * 1024, 0x3B, -2))) borderLoading = 0;
    else if (R_FAILED(threadStart(&borderThread))) { threadClose(&borderThread); borderLoading = 0; }
  }
  if (borderImage) gfx::imageDraw(borderImage, 0, 0, gfx::UI_W, gfx::UI_H);
}

static void drawGame() {
  drawTvBorder();
  {  // framegen gave the GPU back to the game: said once, until it is chosen again
    static bool said = false;
    if (sw2_opt_get(SW2_OPT_MOTION) < picture::MOTION_FRAMEGEN) said = false;
    else if (!said && picture::framegenHeld()) { said = true; showToast("Framegen paused: the game needs all of the graphics chip", 3500); }
  }
  if (captureRequested && !captureAll) return;  // (a screenshot is of the game alone)
  drawStatsBar();
  static double menuBtnUntil = 0;
  if (running && mode == "running" && menuButtonMode == 0) addHit(0, 0, gfx::UI_W, gfx::UI_H, [] { menuBtnUntil = nowMs() + 3000; });  // a touch on the game shows the Menu button
  if (running && mode == "running" && (menuButtonMode == 1 || (menuButtonMode == 0 && nowMs() < menuBtnUntil))) {  // a Menu button to tap
    const float w = 132, h = 64, x = gfx::UI_W - 16 - w, y = 12;
    const bool held = touchHolding(x - 8, y - 8, w + 16, h + 16);
    gfx::rect(x, y, w, h, held ? col(C_ACCENT, 0.7f) : gfx::Color{0, 0, 0, 0.45f}, BTN_RADIUS, 1, gfx::rgb(0xffffff, held ? 0.8f : 0.35f));
    textMid("Menu", x + (w - gfx::textWidth("Menu", 18)) / 2, y, h, 18, gfx::rgb(0xffffff, 0.8f));
    addHit(x - 8, y - 8, w + 16, h + 16, [] { if (mode == "running") openMenu(); });
  }
}

// Compact picture-adjustment panel. The selected menu row remains intact for Back.
static void drawCycleMenu() {
  if (menuIndex < 0 || menuIndex >= (int)menuItems.size()) return;
  const MenuItem& item = menuItems[menuIndex];
  if (!item.option()) return;
  vector<string> choices = item.choices();
  if (choices.empty()) return;
  const int value = std::max(0, std::min((int)choices.size() - 1, item.get()));
  const float w = 560, h = 64, x = (gfx::UI_W - w) / 2, y = gfx::UI_H - h - 18;
  gfx::rect(x, y, w, h, col(C_PANEL, 0.95f), 10, 1, col(C_LINE));
  const float backW = 94, gap = 12, selectorRight = x + w - backW - gap - 12;
  const float selectorW = valueBox(choices[value], selectorRight, y, h, 20, true);
  textMid(gfx::ellipsize(item.label, std::max(80.0f, selectorRight - selectorW - x - 30), 20), x + 16, y, h, 20, col(C_TEXT));
  gfx::rect(x + w - backW - 8, y + 9, backW, h - 18, col(C_BG), 7, 1, col(C_LINE));
  const float kx = x + w - backW + 2, ky = y + (h - 26) / 2;
  const Color fill = keyFillOf(1), ink = keyInkOf(1);
  if (singleJoyConConnected) { gfx::rect(kx, ky, 26, 26, fill, 13); drawFaceGlyph(1, kx + (26 - glyphWidth(18)) / 2, ky + (26 - 18 * 1.25f) / 2, 18, ink); }
  else gfx::badge("B", kx, ky, 26, 26, 13, fill, 15, ink, gfx::BOLD);
  buttonTextMid("Back", kx + 32, y + 9, h - 18, 18, col(C_TEXT));
  if (mode == "cycle") {
    addHit(selectorRight - selectorW - 12, y, selectorW / 2 + 12, h, [] { touchPress |= B_LEFT; });
    addHit(selectorRight - selectorW / 2, y, selectorW / 2 + 12, h, [] { touchPress |= B_RIGHT; });
    addHit(x + w - backW - 8, y + 9, backW, h - 18, [] { touchPress |= B_B; });
  }
}

static void drawMenu() {
  if (!(menuHasTabs && (MENU_CATS[menuCat] == "Picture" || MENU_CATS[menuCat] == "Effects"))) drawMenuBackdrop();
  // The game list's and Settings' layout: accent-bar title, tabs, rows of ROW_H in a list box.
  // The tabbed menu is as wide as Settings and keeps one size (its largest category); other menus
  // (cheats) fit their rows.
  const float padX = 20, padY = 18, panelW = menuHasTabs ? std::max(640.0f, equalTabsWidth(MENU_CATS) + BACK_GAP + BACK_W + 2 * (SHOULDER_W + SHOULDER_GAP) + 2 * padX + 16) : 460, innerW = panelW - 2 * padX;
  const float tabsH = menuHasTabs ? tabRowH() + 10 : 0;
  int n = (int)menuItems.size();
  const int fit = (int)((gfx::UI_H * 0.94f - padY * 2 - 34 - 12 - tabsH - 12) / ROW_H);
  int vis = std::max(4, std::min(menuHasTabs ? std::max(n, menuFixedRows()) : n, fit));
  if (!touchScrolled) {
    if (menuIndex >= 0 && menuIndex < menuTop) menuTop = menuIndex;
    if (menuIndex < 0) menuTop = 0;
    if (menuIndex >= menuTop + vis) menuTop = menuIndex - vis + 1;
  }
  if (menuTop > n - vis) menuTop = std::max(0, n - vis);
  const bool gutter = menuHasTabs || n > vis;  // (tabbed: the scrollbar's gutter always kept)
  float listW = innerW - (gutter ? 16 : 0), listH = vis * ROW_H + 12;
  float h = padY * 2 + 34 + 12 + tabsH + listH;
  float x = (gfx::UI_W - panelW) / 2, y = roundf((gfx::UI_H - h) / 2);
  gfx::rect(x, y, panelW, h, col(C_PANEL), 14, 1, col(C_LINE));
  float cx = x + padX, cy = y + padY;
  panelHeader(cx, cy, gfx::ellipsize(menuTitle, innerW - 20, 26, gfx::BOLD), "");
  cy += 34 + 12;
  addHit(0, 0, gfx::UI_W, gfx::UI_H, [] { touchPress |= B_B; });  // outside the panel: close / back
  addHit(x, y, panelW, h, [] {});
  if (menuHasTabs) {
    drawTabBar(cx + SHOULDER_W + SHOULDER_GAP, cy, MENU_CATS, menuCat, menuIndex < 0 && !menuOnBack ? menuCat : -1, [](int i) { if (i != menuCat) { menuCat = i; openMenu(); } menuIndex = -1; menuOnBack = false; }, false,
               tabRowTabsW(listW));
    drawTabBack(cx, listW - SHOULDER_GAP - SHOULDER_W, cy, menuIndex < 0 && menuOnBack, [] { touchPress |= B_B; });
    drawRowShoulders(cx, listW, cy, [](int d) { menuStep(d); });
    cy += tabsH;
  }
  addHit(cx, cy, listW, listH, nullptr, [n, vis](int rows) { menuTop = std::max(0, std::min(std::max(0, n - vis), menuTop + rows)); touchScrolled = true; });
  gfx::rect(cx, cy, listW, listH, col(C_BG), 10, 1, col(C_LINE));
  for (int k = 0; k < vis && menuTop + k < n; k++) {
    int i = menuTop + k;
    bool active = i == menuIndex || touchHolding(cx + 6, cy + 6 + k * ROW_H, listW - 12, ROW_H);
    float rx = cx + 6, ry = cy + 6 + k * ROW_H, rw = listW - 12;
    if (active) { gfx::rect(rx, ry, rw, ROW_H, col(C_SEL), 6); gfx::rect(rx, ry, 4, ROW_H, col(C_ACCENT), 2); }
    const MenuItem& m = menuItems[i];
    float vw = 0;
    addHit(rx, ry, rw, ROW_H, [i] { if (menuIndex == i) touchPress |= B_A; else menuIndex = i; });
    if (m.option()) {
      vector<string> ch = m.choices(); int v = m.get(); const float opacity = gfx::opacity; if (unavailableSetting(m.label) || (m.label == FPS_ROW && fpsGrey())) gfx::opacity *= 0.4f; vw = valueBox(ch[std::max(0, std::min((int)ch.size() - 1, v))], rx + rw - 12, ry, ROW_H, rowText(), active) + 16; gfx::opacity = opacity;
      addHit(rx + rw - 12 - vw - 4, ry, vw + 16, ROW_H, [i] { menuIndex = i; touchPress |= B_RIGHT; });  // a tap: the next choice (a cycle)
    }
    textMid(gfx::ellipsize(m.label, rw - 28 - vw, rowText()), rx + 16, ry, ROW_H, rowText(), col(C_TEXT));
  }
  scrollbar(cx + listW + 8 - (barW() - 8) / 2, cy, listH, n, vis, menuTop, &menuTop);
}

#include "overlays.inc"  // (shared: sw2ui/source)

/* ---------------- Vibration ----------------
 * The Xbox controller's motors (nc_pad_rumble): both on the deep (low-frequency) band. Devices are set up again
 * when the controller changes. */
struct Vib { HidVibrationDeviceHandle h[2]; int n = 0; u32 key = 0; uint16_t s = 0, w = 0; };
static Vib vibs[4];
// Player 1 reads controller 1 and the attached Joy-Cons together, so rumble follows whichever of the
// two was used last (buttons or a stick off centre), not just whether the Joy-Cons are attached.
static PadState vibNo1, vibHandheld;
static bool vibPadsReady = false, vibUseHandheld = false;
static bool padInUse(PadState* p) {
  if (padGetButtons(p)) return true;
  for (int i = 0; i < 2; i++) { HidAnalogStickState a = padGetStickPos(p, i); if (abs(a.x) > 8000 || abs(a.y) > 8000) return true; }
  return false;
}
static void vibTrackPlayer1() {
  if (!vibPadsReady) { padInitialize(&vibNo1, HidNpadIdType_No1); padInitialize(&vibHandheld, HidNpadIdType_Handheld); vibPadsReady = true; }
  padUpdate(&vibNo1); padUpdate(&vibHandheld);
  const bool no1 = padGetStyleSet(&vibNo1) != 0, hh = padGetStyleSet(&vibHandheld) != 0;
  if (padInUse(&vibNo1)) vibUseHandheld = false;
  else if (padInUse(&vibHandheld)) vibUseHandheld = true;
  if (!no1 && hh) vibUseHandheld = true;  // only one of them connected: that one
  else if (no1 && !hh) vibUseHandheld = false;
}
static void vibSend(int port, PadState* p, uint16_t strong, uint16_t weak) {
  Vib& v = vibs[port];
  if (port == 0) p = vibUseHandheld ? &vibHandheld : &vibNo1;
  u32 style = padGetStyleSet(p);
  HidNpadIdType id = port == 0 ? (vibUseHandheld ? HidNpadIdType_Handheld : HidNpadIdType_No1) : (HidNpadIdType)(HidNpadIdType_No1 + port);
  HidNpadStyleTag tag = id == HidNpadIdType_Handheld ? HidNpadStyleTag_NpadHandheld
                      : (style & HidNpadStyleTag_NpadFullKey) ? HidNpadStyleTag_NpadFullKey
                      : (style & HidNpadStyleTag_NpadJoyDual) ? HidNpadStyleTag_NpadJoyDual : (HidNpadStyleTag)0;
  u32 key = ((u32)id << 16) | (u32)tag;
  if (!tag) { v.n = 0; v.key = 0; return; }
  if (key != v.key) {
    v.key = key; v.n = R_SUCCEEDED(hidInitializeVibrationDevices(v.h, 2, id, tag)) ? 2 : 0; v.s = v.w = 1;  // force a send
  }
  if (!v.n || (strong == v.s && weak == v.w)) return;
  v.s = strong; v.w = weak;
  HidVibrationValue val[2];
  // Both motors combined onto the deep (low-frequency) rumble alone: the small one at half strength. The level scales the result.
  const float big = strong / 65535.0f, small = weak / 65535.0f;
  const float lo = std::min(1.0f, std::max(big, small * 0.5f) * VIB_GAIN[vibLevel]);
  for (auto& x : val) { x.amp_low = lo; x.freq_low = 160.0f; x.amp_high = 0.0f; x.freq_high = 320.0f; }
  hidSendVibrationValues(v.h, val, v.n);
}
static void updateVibration(bool active) {
  vibTrackPlayer1();
  for (int port = 0; port < 4; port++) {
    if (!padStates[port]) continue;
    uint16_t s = 0, w = 0;
    if (active && vibLevel != 0) nc_pad_rumble((unsigned)port, &s, &w);
    vibSend(port, padStates[port], s, w);
  }
}

// Touches: a tap (lifted within ~20 px of where it went down) calls the topmost hit under it; a
// drag that starts on a hit with a drag action moves it by rows. Touch is in 1280 x 720 panel
// points, the interface in UI_W x UI_H.
static std::function<void(int)> flingDrag;  // a swipe's scroll going on after the finger lifted
static float flingV = 0, flingAcc = 0;
#include "touch.inc"  // (shared: sw2ui/source)
static void handleUi(u64 bits) {
  if (fadeBusy()) { touchPress = 0; touchUp = touchDown = false; return; }  // (fading to black: buttons wait)
  Nav ev = navEvents(bits);
  if (ev.up || ev.down || (ev.pressed & (B_A | B_B | B_LEFT | B_RIGHT | B_L | B_R))) touchScrolled = false;
  if (ev.up || ev.down || ev.pressed) stopFling();  // a button stops a swipe's scroll
  ev.pressed |= touchPress; ev.up |= touchUp; ev.down |= touchDown;
  touchPress = 0; touchUp = touchDown = false;
  struct ClearTap { ~ClearTap() { tapThisFrame = false; } } clearTap;  // (whichever way handleUi returns)
  u64 pressed = ev.pressed;
  double t = nowMs();
  if (mode == "browser") {
    if (bits & HidNpadButton_StickRDown) bioScroll += 6;   // the right stick scrolls the description
    if (bits & HidNpadButton_StickRUp) bioScroll -= 6;
    if (footPending >= 0) {  // a footer button was used: its action runs when its flash has shown
      if (t < footActAt) return;
      const int i = footPending; footPending = -1;
      const bool game = selected < (int)roms.size();
      switch (i) {
        case 0: if (game) playGame(roms[selected]); break;  // (asks first if it has save states)
        case 1: if (game) toggleFavourite(roms[selected].name); break;
        case 2: openSearch(); if (focusArea == "list" && roms.empty()) focusArea = "tabs"; break;
        case 3: mode = "settings"; settingsIndex = 0; settingsTop = 0; break;
        case 4: scan(); showToast("List refreshed"); break;
        case 6: openSearch(); if (focusArea == "list" && roms.empty()) focusArea = "tabs"; break;
        case 7: { int& rs = romSortByView[listView]; rs = (rs + 1) % (int)ROM_SORT_LABELS.size(); orderRoms(); saveSettings(); showToast("Sort: " + ROM_SORT_LABELS[rs]); break; }
        case 8: searchQuery.clear(); orderRoms(); showToast("Search cleared"); headIndex = (int)LIST_VIEWS.size(); break;
        case 9: cycleView(); break;
        case 5:
          if (exitArmed) quitApp = true;
          else { exitArmed = t + 3000; showToast("Press Exit again to exit", 3000); }
          break;
      }
      return;
    }
    // the left stick press: the next sort order; the right stick press: the next of the four views
    // (a single Joy-Con's stick press is its own side's: a left Joy-Con sorts, a right one changes the view)
    if (pressed & HidNpadButton_StickL) { exitArmed = 0; pressFooter(7); return; }
    if (pressed & HidNpadButton_StickR) { exitArmed = 0; pressFooter(9); return; }
    // L/ZL and R/ZR cycle the All/Favourites/Recent tabs from anywhere.
    // L / R the tabs (ZL / ZR page); on a single Joy-Con, SL cycles the tabs and SR pages down
    int tabStep = singleJoyConConnected ? ((pressed & B_L) ? 1 : 0) : ((pressed & B_R) ? 1 : 0) - ((pressed & B_L) ? 1 : 0);
    {  // ZL / ZR: a page up / down of the list or the grid
      // held for 0.7 s, it keeps paging (every 0.15 s) until let go
      static double pageHeldSince = 0, pageRepeatAt = 0;
      const u64 pgDown = HidNpadButton_ZR | (singleJoyConConnected ? (u64)B_R : 0);  // (a single Joy-Con: SR)
      const int heldDir = ((bits & pgDown) ? 1 : 0) - ((bits & HidNpadButton_ZL) ? 1 : 0);
      int pageStep = ((pressed & pgDown) ? 1 : 0) - ((pressed & HidNpadButton_ZL) ? 1 : 0);
      if (pageStep) { pageHeldSince = t; pageRepeatAt = t + 700; }
      else if (heldDir && pageHeldSince && t >= pageRepeatAt) { pageStep = heldDir; pageRepeatAt = t + 150; }
      if (!heldDir) pageHeldSince = 0;
      if (pageStep && !roms.empty()) {
        const int page = gridView ? std::max(1, gridCols * gridRowsShown) : std::max(1, std::min((int)roms.size(), maxRows()));
        const int last = (int)roms.size() - 1, fresh = (pressed & (HidNpadButton_ZL | pgDown)) != 0;
        if (fresh && pageStep < 0 && selected == 0) selected = last;           // round: the first page, then the last
        else if (fresh && pageStep > 0 && selected == last) selected = 0;     // and the last, then the first
        else selected = std::max(0, std::min(last, selected + pageStep * page));
        focusArea = "list"; touchScrolled = false;
      }
    }
    if (tabStep) {
      int n = (int)LIST_VIEWS.size();
      listView = (listView + tabStep + n) % n; roms.clear(); orderRoms(); selected = 0;
      if (headIndex >= 0 && headIndex < n) headIndex = listView;
      if (focusArea == "list" && roms.empty()) focusArea = "tabs";
    }
    {  // anything but Exit again (B, or A on the Exit button) disarms it
      const u64 again = B_B | (focusArea == "buttons" && btnIndex == FOOT_EXIT ? (u64)B_A : 0);
      if (exitArmed && (t > exitArmed || (pressed & ~again) || ev.up || ev.down)) exitArmed = 0;
    }
    // The footer buttons' own shortcuts: - Favourite, X Search, Y Refresh, + Settings, B Exit
    // (A plays the highlighted game from the list, or presses the footer button the cursor is on).
    const bool game = selected < (int)roms.size();
    if (pressed & B_MINUS) { if (game) pressFooter(1); return; }
    if (pressed & B_PLUS) { pressFooter(3); return; }
    if (pressed & B_Y) { pressFooter(4); return; }  // Refresh
    if (pressed & B_X) { pressFooter(2); return; }  // Search
    if (pressed & B_B) { pressFooter(5); return; }
    if (focusArea == "list" && roms.empty()) focusArea = "tabs";
    if (focusArea != "list" && focusArea != "buttons") focusArea = "tabs";
    int VIS = std::max(1, std::min((int)roms.size(), maxRows()));
    if (focusArea == "tabs") {  // the header row: tabs, search, sort. Up: the buttons (wrapping round), down: the list
      const int nTabs = (int)LIST_VIEWS.size(), SEARCH = nTabs, CLEAR = nTabs + 1, SORT = nTabs + 2;
      const bool searching = !searchQuery.empty();
      int h = headIndex < 0 ? listView : headIndex;
      if (h == CLEAR && !searching) h = SEARCH;
      if (pressed & B_LEFT) { h = std::max(0, h - 1); if (h == CLEAR && !searching) h = SEARCH; }
      if (pressed & B_RIGHT) { h = std::min(SORT, h + 1); if (h == CLEAR && !searching) h = SORT; }
      headIndex = h;  // moving only highlights: A switches to a tab (L / R and taps switch at once)
      if ((pressed & B_A) && h < nTabs) { if (h != listView) { listView = h; roms.clear(); orderRoms(); } }
      else if ((pressed & B_A) && headIndex == SEARCH) pressFooter(6);
      else if ((pressed & B_A) && headIndex == CLEAR) pressFooter(8);
      else if ((pressed & B_A) && headIndex == SORT) pressFooter(7);
      else if (ev.down) { if (roms.empty()) focusArea = "buttons"; else { focusArea = "list"; selected = 0; } }
      else if (ev.up) { if (roms.empty()) focusArea = "buttons"; else { focusArea = "list"; selected = (int)roms.size() - 1; } }  // round: the last game
    } else if (focusArea == "list" && gridView) {  // the grid: left / right a game, up / down a row
      const int n = (int)roms.size(), c = std::max(1, gridCols);
      if (pressed & B_LEFT) selected = std::max(0, selected - 1);
      if (pressed & B_RIGHT) selected = std::min(n - 1, selected + 1);
      // round: up from the top row to the bottom one, down from the bottom row to the top one (a fresh press;
      // held, it stops at the end)
      const bool freshV = (pressed & (B_UP | B_DOWN | B_SU | B_SD)) != 0;
      if (ev.up) {
        if (selected >= c) selected -= c;
        else if (freshV) focusArea = "tabs";  // the header row first; up again goes round to the bottom row
      }
      if (ev.down) {
        if (selected + c < n) selected += c;
        else if (selected / c < (n - 1) / c) selected = n - 1;  // the last row is short: its last game
        else if (freshV) focusArea = "buttons";  // the footer first; down again goes round to the top row
      }
      if (ev.up || ev.down || (pressed & (B_LEFT | B_RIGHT))) touchScrolled = false;
      if ((pressed & B_A) && game) pressFooter(0);
    } else if (focusArea == "list") {
      // round: up from the first game to the last, down from the last to the first (a fresh press; held, it stops)
      const bool freshV = (pressed & (B_UP | B_DOWN | B_SU | B_SD)) != 0;
      // (the header row first at the top, the footer first at the bottom; one more press goes round)
      if (ev.up) { if (selected > 0) selected--; else if (freshV) focusArea = "tabs"; }
      if (ev.down) { if (selected < (int)roms.size() - 1) selected++; else if (freshV) focusArea = "buttons"; }
      if (pressed & B_LEFT) selected = std::max(0, selected - VIS);
      if (pressed & B_RIGHT) selected = std::min((int)roms.size() - 1, selected + VIS);
      if ((pressed & B_A) && game) pressFooter(0);
    } else {  // the footer buttons: left / right move along them, A presses one
      if (pressed & B_LEFT) btnIndex = (btnIndex + FOOT_N - 1) % FOOT_N;
      if (pressed & B_RIGHT) btnIndex = (btnIndex + 1) % FOOT_N;
      if (ev.up) { if (roms.empty()) focusArea = "tabs"; else { focusArea = "list"; selected = std::min(selected, (int)roms.size() - 1); } }
      if (ev.down) { if (roms.empty()) focusArea = "tabs"; else { focusArea = "list"; selected = 0; } }  // round: the first game
      if ((pressed & B_A) && (game || btnIndex > 1)) pressFooter(FOOT_IDS[btnIndex]);
    }
  } else if (mode == "folders") {
    int total = pickRows(), up = pickAtRoot() ? 0 : 1;
    if (ev.up) pickSel = (pickSel - 1 + total) % total;
    if (ev.down) pickSel = (pickSel + 1) % total;
    if (pressed & B_A) {
      if (pickSel == 0) {
        romDir = pickAtRoot() ? "sdmc:" : pickPath;
        saveSettings(); scan(); mode = "settings";
        showToast(std::to_string(allRoms.size()) + (allRoms.size() == 1 ? " game in " : " games in ") + (romDir.size() > 5 ? romDir.substr(5) : string("/")));
      } else if (up && pickSel == 1) pickLoad(parentDir(pickPath));
      else pickLoad((pickAtRoot() ? string("sdmc:") : pickPath) + "/" + pickDirs[pickSel - 1 - up]);
    } else if (pressed & B_B) mode = "settings";
  } else if (mode == "remap") {
    if (remapStep < 16) {  // listening to the player's own controller
      if (!padConnected(remapWho)) { if (pressed & B_B) mode = remapForGame ? "menu" : "settings"; return; }
      const u64 held = padGetButtons(padStates[remapWho]) & MAPPABLE;
      if (remapWaitRelease) { if (!held) { remapWaitRelease = false; remapDeadline = t + REMAP_WAIT_MS; } return; }
      if (held) {  // this button now presses this Xbox button (and no other)
        const int b = __builtin_ctzll(held);
        for (int i = 0; i < 16; i++) if (remapNew[i] == b) remapNew[i] = -1;
        remapNew[remapStep++] = b; remapWaitRelease = true;
      } else if (t >= remapDeadline) { remapNew[remapStep++] = -1; remapDeadline = t + REMAP_WAIT_MS; }  // skipped: unmapped
      return;
    }
    if (ev.up) remapPick = (remapPick + 2) % 3;
    if (ev.down) remapPick = (remapPick + 1) % 3;
    if (pressed & (B_LEFT)) remapPick = std::max(0, remapPick - 1);
    if (pressed & (B_RIGHT)) remapPick = std::min(2, remapPick + 1);
    if (pressed & B_A) {
      if (remapPick == 0) {
        if (remapForGame) {  // this game's own layout (the other player's starts as the Settings one)
          auto it = gamePadMaps.find(running->name);
          if (it == gamePadMaps.end()) { GamePadMap gm; memcpy(gm.m, padMap, sizeof gm.m); it = gamePadMaps.emplace(running->name, gm).first; }
          memcpy(it->second.m[remapWho], remapNew, sizeof remapNew);
        } else memcpy(padMap[remapWho], remapNew, sizeof remapNew);
        saveSettings();
        showToast("Player " + std::to_string(remapWho + 1) + (remapForGame ? " buttons saved for this game" : " buttons saved"), 2500);
        mode = remapForGame ? "menu" : "settings";
      }
      else if (remapPick == 1) openRemap(remapWho, remapForGame);
      else mode = remapForGame ? "menu" : "settings";
    } else if (pressed & B_B) mode = remapForGame ? "menu" : "settings";
  } else if (mode == "credits") {
    creditsInput(ev.up, ev.down, pressed);
  } else if (mode == "settings") {
    {  // L / R (or ZL / ZR): the next / previous category
      int step = ((pressed & (B_R | HidNpadButton_ZR)) ? 1 : 0) - ((pressed & (B_L | HidNpadButton_ZL)) ? 1 : 0);
      if (step) { settingsStep(step); return; }  // (the tabs, then Back)
    }
    int nItems = (int)SETTINGS_ITEMS.size();
    if (ev.up || ev.down || (pressed & B_B)) { resetArmed = false; resetMapArmed = false; }
    if (settingsIndex < 0) {  // on the category tabs, as the game list's: left / right switch straight away, down to the list
      int last = (int)SETTINGS_CATS.size() - 1;
      if (settingsOnBack) {  // the row's Back button: left back to the tabs, A goes back
        if (pressed & B_LEFT) settingsOnBack = false;
        if (pressed & B_A) { settingsOnBack = false; saveSettings(); mode = "browser"; return; }
      } else if ((pressed & B_RIGHT) && settingsCat == last) settingsOnBack = true;
      else {
        int v = (pressed & B_LEFT) ? std::max(0, settingsCat - 1) : (pressed & B_RIGHT) ? std::min(last, settingsCat + 1) : settingsCat;
        if (v != settingsCat) { settingsCat = v; rebuildSettings(); settingsTop = 0; }
      }
      if (ev.down) { settingsIndex = 0; settingsOnBack = false; }
      else if (ev.up) { settingsIndex = nItems; settingsOnBack = false; return; }  // wraps round to the bottom
      if (pressed & B_B) { saveSettings(); mode = "browser"; }
      return;
    }
    if (ev.up) { if (settingsIndex == 0) { settingsIndex = -1; settingsOnBack = false; return; } settingsIndex--; }
    if (ev.down) { if (settingsIndex >= nItems) { settingsIndex = -1; settingsOnBack = false; return; } settingsIndex++; }  // wraps round to the tabs
    if (settingsIndex < nItems) {
      SettingItem it = SETTINGS_ITEMS[settingsIndex];  // copy: the advanced toggle rebuilds the list
      if (!it.set || unavailableSetting(it.label)) { if (pressed & B_B) { saveSettings(); mode = "browser"; } return; }  // information only (Version)
      int n = (int)it.choices().size();
      settingsByA = (pressed & B_A) != 0;
      if (pressed & B_LEFT) it.set((it.get() - 1 + n) % n);
      else if (pressed & (B_RIGHT | B_A)) it.set((it.get() + 1) % n);
    } else if (pressed & B_A) { saveSettings(); mode = "browser"; return; }
    if (pressed & B_B) { saveSettings(); mode = "browser"; }
  } else if (mode == "cycle") {
    if (pressed & B_B) { mode = "menu"; return; }
    if (pressed & B_LEFT) cycleMenuOption(-1); else if (pressed & B_RIGHT) cycleMenuOption(1);
  } else if (mode == "menu") {
    bool lr = menuCombo(bits);
    if (lr && !comboLatch) { comboLatch = true; closeMenu(); return; }
    if (!lr) comboLatch = false;
    {  // L / R: the next / previous category -- on release, and only for a lone tap, so starting
       // the L + R + L3 + R3 close never switches category first
      static int tapStep = 0; static bool tapSpoilt = false;
      const u64 other = HidNpadButton_StickL | HidNpadButton_StickR;
      if (pressed & (B_L | B_R)) { tapStep = (pressed & B_R) ? 1 : -1; tapSpoilt = (pressed & B_L) && (pressed & B_R); }
      if (tapStep && ((bits & other) || ((bits & HidNpadButton_L) && (bits & HidNpadButton_R)))) tapSpoilt = true;
      if (tapStep && !(bits & (HidNpadButton_L | HidNpadButton_R))) {
        const int step = tapSpoilt ? 0 : tapStep; tapStep = 0;
        if (step && menuHasTabs) { menuStep(step); return; }  // (the tabs, then Back)
      }
    }
    int n = (int)menuItems.size();
    if (menuIndex < 0) {  // on the category tabs, as the game list's: left / right switch straight away, down to the list
      int last = (int)MENU_CATS.size() - 1;
      if (menuOnBack) {  // the row's Back button: left back to the tabs, A closes the menu
        if (pressed & B_LEFT) menuOnBack = false;
        if (pressed & B_A) { menuOnBack = false; closeMenu(); return; }
      } else if ((pressed & B_RIGHT) && menuCat == last) menuOnBack = true;
      else {
        int v = (pressed & B_LEFT) ? std::max(0, menuCat - 1) : (pressed & B_RIGHT) ? std::min(last, menuCat + 1) : menuCat;
        if (v != menuCat) { menuCat = v; openMenu(); menuIndex = -1; return; }
      }
      if (ev.down && n > 0) { menuIndex = 0; menuOnBack = false; }
      else if (ev.up && n > 0) { menuIndex = n - 1; menuOnBack = false; return; }  // wraps round to the bottom
      if ((pressed & B_B) && mode == "menu") closeMenu();
      return;
    }
    if (menuHasTabs) {  // as the game list: up from the first row reaches the tabs, down from the last wraps to them
      if (ev.up) { if (menuIndex == 0) { menuIndex = -1; menuOnBack = false; return; } menuIndex--; }
      if (ev.down) { if (menuIndex >= n - 1) { menuIndex = -1; menuOnBack = false; return; } menuIndex++; }
    } else {
      if (ev.up) menuIndex = (menuIndex - 1 + n) % n;
      if (ev.down) menuIndex = (menuIndex + 1) % n;
    }
    MenuItem item = menuItems[menuIndex];  // copy: actions may replace the list
    if (item.option()) {
      if (pressed & (B_LEFT | B_RIGHT)) { const bool cycle = opensCycleMenu(item); cycleMenuOption((pressed & B_LEFT) ? -1 : 1); if (cycle) { mode = "cycle"; return; } }
      else if (pressed & B_A) cycleMenuOption(1);
    } else if (pressed & B_A) item.action();
    if ((pressed & B_B) && mode == "menu") {
      if (menuHasTabs) closeMenu();
      else openMenu();
    }
  } else if (mode == "updating") {  // the progress box: B cancels
    if (pressed & B_B) { updater::abort(); leaveUpdate(); showToast("Update cancelled", 2500); }
  } else if (mode == "message") {
    if (messageAsk) {
      if (pressed & B_LEFT) messageChoice = 0;
      if (pressed & B_RIGHT) messageChoice = 1;
    }
    if (pressed & (B_A | B_B)) {
      mode = "browser";
      auto then = messageAsk && ((pressed & B_B) || messageChoice == 1) ? messageNo : messageThen;
      messageThen = nullptr; messageNo = nullptr; messageAsk = false;
      if (then) then();
    }
  }
}

// The first time there are games without box art (and the console is online): offer to download it. Asked once.
static void maybeAskArt() {
  if (artAsked || allRoms.empty() || boxart::status().running) return;
  const boxart::System sys = artSystem();
  bool missing = false;
  for (const Rom& r : allRoms) if (!hasInfoFile(r.name)) { missing = true; break; }  // (from the folder's listing)
  if (!missing || !internetConnected()) return;
  artAsked = true; saveSettings();
  showQuestion("Some of your games have no box art or description yet.\n\nDownload them now from ScreenScraper? It needs an internet connection and takes a few seconds a game. You can also do it later in Settings > Library.",
               "Download", "Not now", [] { startBoxArt(false); }, nullptr);
}

// Self-update's boxes, from the check to the end (questions included), are drawn over the game list; the
// progress box (mode "updating"): checking, then the download's bar. Settings comes back when it is over.
static void drawUpdating() {
  const updater::Status u = updater::status();
  gfx::rect(0, 0, gfx::UI_W, gfx::UI_H, gfx::Color{0, 0, 0, 0.75f});
  addHit(0, 0, gfx::UI_W, gfx::UI_H, [] {});  // the game list behind it takes no taps
  const float w = 760, h = 230, x = (gfx::UI_W - w) / 2, y = roundf((gfx::UI_H - h) / 2);
  gfx::rect(x, y, w, h, col(C_PANEL), 14, 1, col(C_LINE));
  const bool dl = u.phase == updater::DOWNLOADING || u.phase == updater::DOWNLOADED;
  const string title = u.phase == updater::DOWNLOADED ? "Installing " + updater::friendlyVersion(u.latestVersion) + "..." :
                       dl ? "Downloading " + updater::friendlyVersion(u.latestVersion) : "Checking for updates...";
  textMid(title, x + 30, y + 24, 40, 24, col(C_TEXT), gfx::BOLD);
  const float bx = x + 30, by = y + 86, bw = w - 60, bh = 26;
  gfx::rect(bx, by, bw, bh, col(C_BG), bh / 2, 1, col(C_LINE));
  if (dl && u.size) {
    const float f = std::min(1.0f, (float)u.got / (float)u.size);
    if (f > 0) gfx::rect(bx, by, std::max(bh, bw * f), bh, col(C_ACCENT), bh / 2);
    char info[64]; snprintf(info, sizeof info, "%.1f of %.1f MB  (%d%%)", u.got / 1048576.0, u.size / 1048576.0, (int)(f * 100));
    textMid(info, bx, by + bh + 10, 30, 20, col(C_DIM));
  }
  if (u.phase != updater::DOWNLOADED) {
    glyphText("{B} Cancel", x + 30, y + h - 46, 20, col(C_DIM));
    addHit(x + 20, y + h - 56, 200, 46, [] { touchPress |= B_B; });
  }
}
static void installUpdate() {
  saveSettings();
  updater::stop();
  romfsExit();  // romfs holds the running file open
  string err;
  if (!updater::install(err)) {
    romfsInit();
    record("update: install failed: %s", err.c_str());
    updater::reset(); showMessage("The update could not be installed: " + err + "\n\nYour current version is unchanged.", [] { leaveUpdate(); });
    return;
  }
  record("update: installed %s over %s", updater::status().latestVersion.c_str(), appSelfPath.c_str());
  if (envHasNextLoad()) envSetNextLoad(appSelfPath.c_str(), ("\"" + appSelfPath + "\"").c_str());  // starts again, updated (else the player starts it)
  quitApp = true;
}
// Check for updates at start: a quiet check at each start, with internet.
// Check for updates at start (on by default): a quiet check at each start, with internet.
static bool updateStartPending = true;
static void startQuietUpdateCheck() {
  if (!internetConnected()) return;
  quietUpdateCheck = true; updateReturnMode = "browser";
  if (!updater::check((updater::Channel)effectiveUpdateChannel())) quietUpdateCheck = false;
}
static void maybeStartUpdateCheck() { if (autoUpdateCheck) startQuietUpdateCheck(); }
static void pollUpdater() {
  static updater::Phase shown = updater::IDLE;
  const updater::Status u = updater::status();
  if (u.phase == shown) return;
  if (running || (mode != "settings" && mode != "browser" && mode != "updating")) return;  // (asks in the menus, never over a game)
  shown = u.phase;
  if (quietUpdateCheck) {  // the check at start: silent unless a version not offered before is out
    if (u.phase == updater::CHECKING) return;
    quietUpdateCheck = false;
    if (u.phase == updater::CHECKED && u.compare > 0 && u.hasAsset && u.latestVersion != updateAnnounced && !running && mode == "browser") {
      updateAnnounced = u.latestVersion; saveSettings();
      record("update: offered %s at start (running %s)", u.latestVersion.c_str(), APP_VERSION);
      updateReturnMode = "browser"; updateScreen = true;
      const string mb = std::to_string((int)((u.size + 524288) / 1048576)) + " MB";
      showQuestion("Version " + updater::friendlyVersion(u.latestVersion) + " of SW2XBOX is available (you have " + updater::friendlyVersion(APP_VERSION) + ").\n\nDownload it now? It is " + mb + ".",
                   "Download", "Not now", [] { if (updater::download()) mode = "updating"; else leaveUpdate(); }, [] { updater::reset(); leaveUpdate(); });
    } else { updater::reset(); shown = updater::IDLE; }
    return;
  }
  const string have = updater::friendlyVersion(APP_VERSION), latest = updater::friendlyVersion(u.latestVersion);
  const string ch = channelName(effectiveUpdateChannel());
  if (u.phase == updater::FAILED) { record("update: %s", u.message.c_str()); showMessage(u.message, [] { updater::reset(); leaveUpdate(); }); }
  else if (u.phase == updater::CHECKED) {
    record("update: %s channel: %s (running %s)", ch.c_str(), u.latestVersion.c_str(), APP_VERSION);
    const string mb = std::to_string((int)((u.size + 524288) / 1048576)) + " MB";
    if (u.compare == 0) { leaveUpdate(); showToast("You have the newest " + ch + " version (" + have + ")", 3500); updater::reset(); shown = updater::IDLE; }
    else if (!u.hasAsset) { showMessage("Version " + latest + " has no download for this app yet. Try again later.", [] { updater::reset(); leaveUpdate(); }); }
    else if (u.compare > 0)
      showQuestion("Version " + latest + " is available (you have " + have + ").\n\nDownload it now? It is " + mb + ".",
                   "Download", "Not now", [] { if (updater::download()) mode = "updating"; else leaveUpdate(); }, [] { updater::reset(); leaveUpdate(); });
    else
      showQuestion("The newest " + ch + " version is " + latest + ", older than the version you have (" + have + ").\n\nInstall " + latest + " instead? It is " + mb + ".",
                   "Install", "Keep mine", [] { if (updater::download()) mode = "updating"; else leaveUpdate(); }, [] { updater::reset(); leaveUpdate(); });
  } else if (u.phase == updater::DOWNLOADED) {  // installs at once: it starts from Settings, so nothing is left unsaved
    record("update: %s downloaded", u.latestVersion.c_str());
    installUpdate();
  } else if (u.phase == updater::IDLE) shown = updater::IDLE;
}

static PanelFade menuFade, settingsFade, cycleFade;  // (fade.inc)
// Settings over the game list, blurred and dark behind, at its fade's opacity.
static void drawSettingsFaded() {
  const size_t h0 = hits.size();
  gfx::opacity = settingsFade.alpha(); gfx::blurBackdrop(0.45f); drawSettings(); gfx::opacity = 1;
  if (mode != "settings") hits.resize(h0);  // (closed: its touch targets went with it)
}

/* ---------------- A frame ---------------- */
static PadState pads[4];
static double lastFrameAt = 0;
// The controllers: their state for the menus and the game. p1: player 1's, updated already (main.c's), or NULL.
static void readPads(PadState* p1) {
  static bool made = false;
  if (!made) {
    made = true;
    padConfigureInput(4, HidNpadStyleSet_NpadStandard);
    padInitialize(&pads[0], HidNpadIdType_No1, HidNpadIdType_Handheld);
    padInitialize(&pads[1], HidNpadIdType_No2); padInitialize(&pads[2], HidNpadIdType_No3); padInitialize(&pads[3], HidNpadIdType_No4);
    hidInitializeTouchScreen();
  }
  for (int i = p1 ? 1 : 0; i < 4; i++) padUpdate(&pads[i]);
  padStates[0] = p1 ? p1 : &pads[0];
  for (int i = 1; i < 4; i++) padStates[i] = &pads[i];
  singleJoyConConnected = false;
  for (PadState* p : padStates) if (padIsConnected(p)) {
    const u32 st = padGetStyleSet(p);
    if (st == HidNpadStyleTag_NpadJoyLeft || st == HidNpadStyleTag_NpadJoyRight) singleJoyConConnected = true;
  }
  {  // the right stick turns the box art (not with a single Joy-Con: its stick moves the cursor)
    const HidAnalogStickState r1 = padGetStickPos(padStates[0], 1), r2 = padGetStickPos(padStates[1], 1);
    const HidAnalogStickState& r = abs(r2.x) + abs(r2.y) > abs(r1.x) + abs(r1.y) ? r2 : r1;
    artStickX = singleJoyConConnected ? 0 : std::max(-1.0f, std::min(1.0f, r.x / (float)JOYSTICK_MAX));
    artStickY = singleJoyConConnected ? 0 : std::max(-1.0f, std::min(1.0f, r.y / (float)JOYSTICK_MAX));
  }
}
static u64 menuBits() { u64 b = 0; for (PadState* p : padStates) b |= uiBits(p, padGetButtons(p)); return b; }  // every player's controller drives the menus
static bool overGame() { return running && !fadeLoading && (mode == "running" || mode == "menu" || mode == "cycle" || mode == "remap" || mode == "message"); }
static void drawScene() {
  if (running) {
    if (!overGame()) return;  // (loading: black)
    drawGame();
    if (mode == "menu" || ((mode == "running" || mode == "cycle") && menuFade.alpha() > 0)) {  // (closed: it fades out over the game)
      const size_t h0 = hits.size();
      gfx::opacity = menuFade.alpha(); drawMenu(); gfx::opacity = 1;
      if (mode != "menu") hits.resize(h0);  // (its touch targets went with it)
    }
    if (mode == "cycle" || ((mode == "menu" || mode == "running") && cycleFade.alpha() > 0)) {
      const size_t h0 = hits.size();
      gfx::opacity = cycleFade.alpha(); drawCycleMenu(); gfx::opacity = 1;
      if (mode != "cycle") hits.resize(h0);
    }
    if (mode == "remap") { drawMenuBackdrop(); drawRemap(); }
  } else if (updateScreen && (mode == "updating" || mode == "message")) drawBrowser();  // the update's boxes: over the game list
  else if (mode == "settings") { drawBrowser(); drawSettingsFaded(); }  // (the game list behind, blurred and dark)
  else if (mode == "credits") drawCredits();
  else if (mode == "remap") drawRemap();
  else if (mode == "folders") drawFolderPicker();
  else { drawBrowser(); if (mode == "browser" && settingsFade.alpha() > 0) drawSettingsFaded(); }  // (closed: it fades out)
  if (mode == "message") drawMessage();
  if (mode == "updating") drawUpdating();
}
static void takeScreenshot() {
  captureRequested = captureAll = false;
  char name[64]; time_t tt = time(nullptr); struct tm lt = *localtime(&tt);
  snprintf(name, sizeof name, "%04d%02d%02d-%02d%02d%02d.png", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec);
  if (!captureName.empty()) { snprintf(name, sizeof name, "%s.png", captureName.c_str()); captureName.clear(); }
  const string dir = string(DATA_DIR) + "/screenshots";
  mkdir(dir.c_str(), 0777);
  const bool ok = gfx::screenshot((dir + "/" + name).c_str(), true);
  record("screenshot %s: %s", name, ok ? "taken" : "failed");
  showToast(ok ? string("Screenshot saved: ") + name : "Screenshot failed");
}
// Everything the front end shows now, as one frame (gfx::vkRecord draws it when the presenter presents).
static void buildFrame(bool clear) {
  uint32_t w = 0, h = 0; bool copy = false;
  if (!sw2_video_ui_target(&w, &h, &copy)) return;
  gfx::vkTarget(w, h, copy);
  gfx::beginFrame(running ? gfx::Color{0, 0, 0, clear ? 1.0f : 0.0f} : col(C_BG));
  hits.clear();  // drawing below registers this frame's touch targets
  const double t = nowMs();
  {  // Settings and the in-game menu fade in and out quickly (from and back to the game list or the game only)
    static string drawnMode;
    if (mode != drawnMode) {
      if (mode == "menu" && running) menuFade.open(drawnMode == "running" || drawnMode == "cycle");
      else if (drawnMode == "menu") menuFade.close(mode == "running" || mode == "cycle");
      if (mode == "cycle") cycleFade.open(true); else if (drawnMode == "cycle") cycleFade.close(true);
      if (mode == "settings") settingsFade.open(drawnMode == "browser");
      else if (drawnMode == "settings") settingsFade.close(mode == "browser");
      drawnMode = mode;
    }
  }
  if (toastUntil && t > toastUntil) toastUntil = 0;
  // Save screenshot: only once the menus have fully faded out, so it shows the game alone.
  const bool capture = captureRequested && (!running || captureAll || (mode == "running" && menuFade.alpha() <= 0 && cycleFade.alpha() <= 0));
  if (captureRequested && !capture) { captureRequested = false; drawScene(); captureRequested = true; }
  else drawScene();
  const bool last = captureAll;  // (a test run's: with the fade and the loading screen too, after them)
  if (capture && !last) takeScreenshot();  // (what is drawn so far; its message is drawn after it)
  toastRaise = mode == "cycle" || cycleFade.alpha() > 0 ? 72 : 0;  // (messages go above the cycle menu, not over it)
  drawToast();
  drawFade();  // (over everything)
  if (loadingWanted()) { drawLoadingText(); drawPrecompileBar(); }
  else loadingDone();
  if (capture && last) takeScreenshot();
  gfx::endFrame(0);
}

/* ---------------- The C side (front.h) ---------------- */
#ifdef __SWITCH__
// The shared network code (boxart::netUp) starts the sockets, but main.c already has, for its log: the Makefile
// gives it this in place of socketInitialize, which refuses a second start.
#undef socketInitialize
extern "C" Result socketInitialize(const SocketInitConfig* config);
extern "C" Result sw2_socket_initialize(const SocketInitConfig* config) {
  const Result rc = socketInitialize(config);
  return rc == MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized) ? 0 : rc;
}
#endif
static const char* NEXT_FILE() { static const string p = string(DATA_DIR) + "/next.json"; return p.c_str(); }
bool sw2_front_on(void) { return frontOn; }
void sw2_front_forget_next(void) { remove(NEXT_FILE()); }
void sw2_front_record(VkCommandBuffer cb, VkImage image, VkImageView view, VkFormat format, uint32_t w, uint32_t h) {
  if (frontOn) gfx::vkRecord({cb, image, view, format, w, h});
}

// The box art's loaders and any download end (a game needs every core, and the program must not go from under them).
static void stopBackground() {
  coverLoaderStop();
  updater::stop();
  boxart::stop();
}
void sw2_front_close(void) {
  if (!frontOn) return;
  stopBackground();
  frontOn = false;
  picture::detach();
  borderStop();
  gfx::vkDetach();
  romfsExit();
}

// A script of button presses for unattended checks: SW2XBOX_UIKEYS="2.0:A,3.5:DOWN,5:SHOT" (seconds from the
// list's start; SHOT saves the screen as screenshots/ui-<n>.png).
static u64 scriptedBits() {
  static const char* spec = getenv("SW2XBOX_UIKEYS");
  static double t0 = nowMs();
  static int shots = 0;
  if (!spec) return 0;
  static const struct { const char* name; u64 bit; } KEYS[] = {
      {"A", B_A}, {"B", B_B}, {"X", B_X}, {"Y", B_Y}, {"L", B_L}, {"R", B_R}, {"ZL", HidNpadButton_ZL}, {"ZR", HidNpadButton_ZR}, {"PLUS", B_PLUS}, {"MINUS", B_MINUS},
      {"UP", B_UP}, {"DOWN", B_DOWN}, {"LEFT", B_LEFT}, {"RIGHT", B_RIGHT}, {"MENU", (u64)HidNpadButton_L | HidNpadButton_R | HidNpadButton_StickL | HidNpadButton_StickR}};
  const double t = (nowMs() - t0) / 1000;
  u64 bits = 0; int n = 0;
  for (const char* p = spec; *p;) {
    double at = 0; char key[16] = ""; int used = 0;
    if (sscanf(p, "%lf:%15[A-Z]%n", &at, key, &used) != 2) break;
    if (!strcmp(key, "SHOT")) { if (n++ == shots && t >= at) { shots++; captureName = "ui-" + std::to_string(shots); captureRequested = captureAll = true; } }
    else if (t >= at && t < at + 0.12) for (auto& k : KEYS) if (!strcmp(key, k.name)) bits |= k.bit;
    p += used; if (*p == ',') p++; else break;
  }
  return bits;
}

bool sw2_front_open(const char* self) {
  if (frontOn) return true;
  romfsInit();
  mkdir(DATA_DIR, 0777);
  Sw2UiHost h{};
  if (!sw2_video_ui_host(&h)) return false;
  const gfx::VkHost host{h.phys, h.dev, h.t, h.anisotropy};
  string err;
  if (!gfx::vkAttach(host, err)) { record("front end off: %s", err.c_str()); return false; }
  frontOn = true;
  picture::attach(h);
  if (self && *self) appSelfPath = self;
  graphImage = gfx::imageCreate(GRAPH_W, GRAPH_H);
  resetGraph();
  fadeEarly = true;
  fadeHold = [] { return quitGameWanted; };  // (quitting: black until the game has stopped)
  loadSettings();
  loadDateFormat();
  loadPlaytime();
  rebuildSettings();
  updater::configure({"Rodpad/SW2XBOX", "sw2xbox.nro", APP_VERSION, appSelfPath.empty() ? string(DATA_DIR) + "/sw2xbox.nro" : appSelfPath, "SW2XBOX-updater"});
  updater::cleanup();  // a previous update's old file
  record("front end %s: theme %s, %s", APP_VERSION, THEMES[themeIndex].name, gridView ? "grid" : "list");
  return true;
}

static bool given(char* path, size_t len) {
  if (!running) return false;
  snprintf(path, len, "%s", running->path.c_str());
  stopBackground();
  // the list's pictures go: the memory is the game's
  clearArtCache(); for (auto& kv : coverCache) if (kv.second.img) gfx::imageDestroy(kv.second.img);
  coverCache.clear(); if (starImg) { gfx::imageDestroy(starImg); starImg = nullptr; }
  return true;
}
bool sw2_front_run(char* path, size_t len) {
  if (!frontOn) return false;
  scan();
  {  // what the last game left (sw2_front_ended): the message why it stopped, or the game to start again
    string t; Json j;
    if (readText(NEXT_FILE(), t) && Json::parse(t, j) && j.type == Json::OBJ) {
      remove(NEXT_FILE());
      auto str = [&](const char* k) { const Json* v = j.get(k); return v && v->isStr() ? v->s : string(); };
      const string name = str("name"), why = str("why");
      for (size_t i = 0; i < roms.size(); i++) if (roms[i].name == name) selected = (int)i;
      if (!why.empty()) showMessage(displayName(name) + " stopped:\n\n" + why, nullptr);
      else if (flag(j.get("restart"), false)) for (const Rom& r : allRoms) if (r.name == name) { playGame(r); break; }
      if (mode == "browser" && !fadeBusy()) fadeInStart = -1;  // (back from a game: the list fades in)
    }
  }
  listRunning = true;
  uint64_t shownHash = 0; double shownAt = 0;
  while (!quitApp && appletMainLoop()) {
    readPads(nullptr);
    touchUpdate();
    handleUi(menuBits() | scriptedBits());
    pollUpdater();
    {  // box art: loaded again as it arrives; how it went when the run ends
      static bool artWasRunning = false; static int artSeen = 0;
      auto& b = boxart::status();
      if (b.running && b.found != artSeen) { artSeen = b.found; clearArtCache(); staleCovers(false); }
      if (mode == "browser" && artCheckPending && !fadeBusy()) { artCheckPending = false; maybeAskArt(); }
      if (mode == "browser" && updateStartPending && !fadeBusy()) { updateStartPending = false; maybeStartUpdateCheck(); }  // (after the box art question, if any)
      if (artWasRunning && !b.running) { clearArtCache(); staleCovers(true); resetTitles(); orderRoms(); artSeen = 0; showToast(b.message, 4000); }
      artWasRunning = b.running;
      if (titleIndexDirty && !b.running) saveTitleIndex();  // (new titles read: kept for the next start)
    }
    buildFrame(true);
    // the same picture again: the screen keeps it (still shown a few times a second)
    const uint64_t hash = gfx::vkFrameHash(); const double now = nowMs();
    if (hash != shownHash || gfx::vkAnimating() || now - shownAt > 100) { sw2_video_ui_present(); shownHash = hash; shownAt = now; }
    else svcSleepThread(8000000);
    fadeStep();  // (the screen is kept: the game's start)
    if (running) break;
  }
  listRunning = false;
  if (!running) saveSettings();
  return given(path, len);
}
void sw2_front_game(const char* path) {
  if (!frontOn || running) return;
  agentRun = true;
  const string p = path; const size_t slash = p.rfind('/');
  startGame(slash == string::npos ? Rom{p, ""} : Rom{p.substr(slash + 1), p.substr(0, slash)});
  fadeLoading = true; fadeInStart = -1;
}
void sw2_front_loading_frame(void) {
  if (!frontOn || !running) return;
  buildFrame(true);
  sw2_video_ui_present();
  fadeStep();
}
void sw2_front_game_shown(void) { if (frontOn && fadeLoading) { fadeLoadDone(); if (fadeAction) { fadeAction = nullptr; if (fadeCover) { fadeCover = false; gfx::snapshotFree(); } fadeInStart = -1; } } }

bool sw2_front_menu_open(void) { return frontOn && running && !fadeLoading && mode != "running"; }
bool sw2_front_playing(void) {
  return frontOn && running && mode == "running" && !fadeLoading && !fadeBusy() && fadeInStart == 0 && menuFade.alpha() <= 0 && cycleFade.alpha() <= 0 && !captureRequested;
}
// (Not for textures to upload: over a game they go with its next picture. Asking for a present for them, the stats'
// graph made a game at 60 on a VRR screen present 120 times a second, unevenly.)
bool sw2_front_wants_frames(void) {
  return frontOn && (mode != "running" || fadeLoading || fadeBusy() || fadeInStart != 0 || toastUntil > 0 || captureRequested || menuFade.alpha() > 0 || cycleFade.alpha() > 0 || gfx::vkAnimating(false));
}
bool sw2_front_quit_wanted(void) { return quitGameWanted; }

void sw2_front_frame(void) {
  if (!frontOn) return;
  const double t = nowMs();
  {  // the time played (not while the game is held), saved every 5 minutes
    const double dt = lastFrameAt ? std::min(100.0, t - lastFrameAt) : 0;
    lastFrameAt = t;
    if (running && !fadeLoading && !menuPaused) playAccumSec += dt / 1000;
    if (running && t - playSavedAt >= 300000) { playSavedAt = t; flushPlaytime(running->name); }
  }
  if (const int level = sw2_opt_get(SW2_OPT_STATS)) {
    static double textAt = 0;
    if (t - textAt >= 500) { textAt = t; char s[700] = ""; sw2_video_stats_text(level, s, sizeof s); statsText = s; }
    if (level == 3) {
      static unsigned seq = 0; float iv[64];
      const int n = sw2_video_frame_times(&seq, iv, 64);
      if (graphSkipBacklog) graphSkipBacklog = false;
      else for (int i = 0; i < n; i++) if (iv[i] > 0 && iv[i] < 1000) drawGraph(iv[i]);
    }
  }
  buildFrame(false);
}
void sw2_front_input(PadState* pad1, NcPadState* p1) {
  *p1 = NcPadState{};
  if (!frontOn || !running) return;
  fadeStep();  // (the last frame is on screen)
  readPads(pad1);
  touchUpdate();
  const u64 scripted = scriptedBits();
  {  // who is connected, once it has settled for half a second: the Xbox sees the same controllers
    static unsigned mask = 1, seen = 1; static double since = 0;
    unsigned now = 1;  // (player 1's always is)
    for (int i = 1; i < 4; i++) if (padIsConnected(padStates[i])) now |= 1u << i;
    if (now != seen) { seen = now; since = nowMs(); }
    if (seen != mask && nowMs() - since > 500) { mask = seen; nc_dev_ohci_set_pads(mask); record("controllers: players %s%s%s%s", "1", mask & 2 ? " 2" : "", mask & 4 ? " 3" : "", mask & 8 ? " 4" : ""); }
  }
  const bool was = mode == "running";
  if (was && !fadeBusy()) {
    const u64 bits = padGetButtons(padStates[0]) | padGetButtons(padStates[1]) | padGetButtons(padStates[2]) | padGetButtons(padStates[3]);
    bool combo = menuCombo(scripted);
    for (PadState* p : padStates) combo = combo || menuCombo(padGetButtons(p));
    if (combo && !comboLatch) { comboLatch = true; lastBits = bits | scripted; menuCat = 0; openMenu(); }  // (opens on Game)
    if (!combo) comboLatch = false;
  } else if (!was) handleUi(menuBits() | scripted);
  if (touchPress && mode == "running") touchPress = 0;
  // Buttons still held from a menu (the A that chose Resume, the one that started the game) do not reach the
  // game until they are let go.
  static u64 heldFromMenu[4] = {~0ull, ~0ull, ~0ull, ~0ull};
  const bool playing = mode == "running" && !fadeBusy();
  for (int i = 0; i < 4; i++) {
    const u64 b = padGetButtons(padStates[i]);
    if (!was || !playing) heldFromMenu[i] = ~0ull;
    heldFromMenu[i] &= b;
    const NcPadState s = playing ? guestPad(i, b & ~heldFromMenu[i]) : NcPadState{};
    if (i == 0) *p1 = s; else nc_pad_set((unsigned)i, &s);
  }
  updateVibration(playing);
}
void sw2_front_note(const char* text, unsigned seconds) { if (frontOn && text && *text) showToast(text, seconds ? seconds * 1000.0 : 1e9); }

void sw2_front_relaunching(void) { restartGame = quitGameWanted = true; }
bool sw2_front_ended(const char* why) {
  if (!frontOn || !running) return false;
  const bool failed = why && *why && !quitGameWanted;
  pauseGame(false);
  updateVibration(false);
  flushPlaytime(running->name);
  saveSettings();
  Json j = Json::object();
  j.set("name", Json::string(running->name)); j.set("restart", Json::boolean(restartGame));
  if (failed) j.set("why", Json::string(why));
  writeText(NEXT_FILE(), j.dump());
  if (!appSelfPath.empty() && envHasNextLoad()) return true;
  sw2_front_forget_next();
  return false;
}
