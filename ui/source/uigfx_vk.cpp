// SW2XBOX: SW2UI's drawing with Vulkan (see uigfx_vk.h). The text, rectangle and box layout is SW2UI's
// uigfx.cpp (MIT, the same author), so every screen looks as in the other SW2 emulators; here each call adds
// quads to a list, which vkRecord turns into draws in the presenter's command buffer.
#include "uigfx_vk.h"
#include "ui_spv.h"

#include <switch.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include FT_OUTLINE_H
#include FT_SYNTHESIS_H
#include <math.h>
#include <png.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <map>
#include <memory>

namespace gfx {

/* ---------------- The device ---------------- */
static VkHost host;
static bool attached = false;
#define VK (*host.t)
static uint32_t targetW = SCREEN_W, targetH = SCREEN_H;
static bool canCopy = true;
static float US = UI_SCALE;  // UI units -> the target's pixels
static VkPhysicalDeviceMemoryProperties memProps;
static float maxAniso = 0;
static uint64_t recNo = 0;  // vkRecord calls so far

double swapMs = 0, waitMs = 0;
float borderScale = 1, opacity = 1;
bool squareCorners = false, textShadow = true, italic = false, iconItalic = false;

Color rgb(uint32_t hex, float alpha) { return Color{((hex >> 16) & 255) / 255.0f, ((hex >> 8) & 255) / 255.0f, (hex & 255) / 255.0f, alpha}; }

static int memType(uint32_t bits, VkMemoryPropertyFlags want) {
  for (uint32_t i = 0; i < memProps.memoryTypeCount; i++)
    if ((bits >> i & 1) && (memProps.memoryTypes[i].propertyFlags & want) == want) return (int)i;
  return -1;
}

struct Buffer { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; uint8_t* map = nullptr; VkDeviceSize size = 0; };
static void bufferDestroy(Buffer& b) {
  if (b.map) VK.vkUnmapMemory(host.dev, b.mem);
  if (b.buf) VK.vkDestroyBuffer(host.dev, b.buf, nullptr);
  if (b.mem) VK.vkFreeMemory(host.dev, b.mem, nullptr);
  b = Buffer();
}
static bool bufferCreate(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage) {
  b = Buffer();
  VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  ci.size = size; ci.usage = usage;
  if (VK.vkCreateBuffer(host.dev, &ci, nullptr, &b.buf) != VK_SUCCESS) { b.buf = VK_NULL_HANDLE; return false; }
  VkMemoryRequirements mr;
  VK.vkGetBufferMemoryRequirements(host.dev, b.buf, &mr);
  const int mt = memType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = mr.size; ai.memoryTypeIndex = (uint32_t)mt;
  if (mt < 0 || VK.vkAllocateMemory(host.dev, &ai, nullptr, &b.mem) != VK_SUCCESS) { b.mem = VK_NULL_HANDLE; bufferDestroy(b); return false; }
  void* p = nullptr;
  if (VK.vkBindBufferMemory(host.dev, b.buf, b.mem, 0) != VK_SUCCESS || VK.vkMapMemory(host.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) { bufferDestroy(b); return false; }
  b.map = (uint8_t*)p; b.size = size;
  return true;
}

// A texture: the image, its view and its descriptor set.
struct Tex { VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; VkDescriptorSet set = VK_NULL_HANDLE; VkDescriptorPool pool = VK_NULL_HANDLE; uint32_t w = 0, h = 0, mips = 1; bool laid = false; };
static VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
static VkPipelineLayout layout = VK_NULL_HANDLE;
static std::vector<VkDescriptorPool> pools;  // SETS_A_POOL each, made as they fill
static const uint32_t SETS_A_POOL = 128;
enum { S_NEAREST, S_LINEAR, S_MIPMAP, S_COUNT };
static VkSampler samplers[S_COUNT];

static bool setAlloc(Tex& t) {
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorSetCount = 1; ai.pSetLayouts = &dsl;
  for (VkDescriptorPool p : pools) {
    ai.descriptorPool = p;
    if (VK.vkAllocateDescriptorSets(host.dev, &ai, &t.set) == VK_SUCCESS) { t.pool = p; return true; }
  }
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SETS_A_POOL};
  VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  ci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT; ci.maxSets = SETS_A_POOL; ci.poolSizeCount = 1; ci.pPoolSizes = &ps;
  VkDescriptorPool p;
  if (VK.vkCreateDescriptorPool(host.dev, &ci, nullptr, &p) != VK_SUCCESS) return false;
  pools.push_back(p); ai.descriptorPool = p;
  if (VK.vkAllocateDescriptorSets(host.dev, &ai, &t.set) != VK_SUCCESS) { t.set = VK_NULL_HANDLE; return false; }
  t.pool = p;
  return true;
}
static void texDestroy(Tex& t) {
  if (t.set) VK.vkFreeDescriptorSets(host.dev, t.pool, 1, &t.set);
  if (t.view) VK.vkDestroyImageView(host.dev, t.view, nullptr);
  if (t.img) VK.vkDestroyImage(host.dev, t.img, nullptr);
  if (t.mem) VK.vkFreeMemory(host.dev, t.mem, nullptr);
  t = Tex();
}
static bool texCreate(Tex& t, uint32_t w, uint32_t h, VkFormat fmt, uint32_t mips, VkImageUsageFlags usage, int sampler) {
  t = Tex(); t.w = w; t.h = h; t.mips = mips;
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt; ci.extent = {w, h, 1}; ci.mipLevels = mips; ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
  if (VK.vkCreateImage(host.dev, &ci, nullptr, &t.img) != VK_SUCCESS) { t.img = VK_NULL_HANDLE; return false; }
  VkMemoryRequirements mr;
  VK.vkGetImageMemoryRequirements(host.dev, t.img, &mr);
  int mt = memType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (mt < 0) mt = memType(mr.memoryTypeBits, 0);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = mr.size; ai.memoryTypeIndex = (uint32_t)mt;
  if (mt < 0 || VK.vkAllocateMemory(host.dev, &ai, nullptr, &t.mem) != VK_SUCCESS) { t.mem = VK_NULL_HANDLE; texDestroy(t); return false; }
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = t.img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt; vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
  if (VK.vkBindImageMemory(host.dev, t.img, t.mem, 0) != VK_SUCCESS || VK.vkCreateImageView(host.dev, &vi, nullptr, &t.view) != VK_SUCCESS || !setAlloc(t)) { texDestroy(t); return false; }
  VkDescriptorImageInfo ii{samplers[sampler], t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  wr.dstSet = t.set; wr.descriptorCount = 1; wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr.pImageInfo = &ii;
  VK.vkUpdateDescriptorSets(host.dev, 1, &wr, 0, nullptr);
  return true;
}

// What a frame in flight may still use goes once that frame is done.
struct Retired { uint64_t at; Tex tex; Buffer buf; };
static std::vector<Retired> retired;
static void retire(Tex& t) { if (t.img) retired.push_back({recNo + 1, t, Buffer()}); t = Tex(); }
static void retire(Buffer& b) { if (b.buf) retired.push_back({recNo + 1, Tex(), b}); b = Buffer(); }
static void freeRetired(bool all) {
  size_t keep = 0;
  for (size_t i = 0; i < retired.size(); i++) {
    if (all || recNo >= retired[i].at + VK_FRAMES) { texDestroy(retired[i].tex); bufferDestroy(retired[i].buf); }
    else retired[keep++] = retired[i];
  }
  retired.resize(keep);
}

/* ---------------- The frame's list ---------------- */
struct Vertex { float pos[4]; float uv[2]; uint32_t color, border; float rect[4]; float param[4]; };
static_assert(sizeof(Vertex) == 64, "ui.vert's inputs");
enum { M_RECT, M_IMAGE, M_TEXT, M_FACE, M_FACETEX };
struct Cmd {
  enum Kind { DRAW, BLUR, TAKE, KEPT, SHOT } kind;
  uint32_t first = 0, count = 0;  // quads
  VkDescriptorSet set = VK_NULL_HANDLE;
  VkRect2D scissor{};
  float dim = 1, alpha = 1;
};
static std::vector<Vertex> verts;
static std::vector<Cmd> cmds;
static VkRect2D scissor{};
static bool building = false, pending = false;
static uint64_t frameHash = 0;

static uint32_t pack(Color c, float alpha = 1) {
  auto b = [](float v) { return (uint32_t)(std::max(0.0f, std::min(1.0f, v)) * 255 + 0.5f); };
  return b(c.r) | b(c.g) << 8 | b(c.b) << 16 | b(c.a * alpha) << 24;
}
// set: null when the shape samples nothing (it joins whatever batch is open).
static Vertex* addQuad(VkDescriptorSet set) {
  Cmd* c = cmds.empty() ? nullptr : &cmds.back();
  const bool join = c && c->kind == Cmd::DRAW && (!set || !c->set || c->set == set) && !memcmp(&c->scissor, &scissor, sizeof scissor);
  if (!join) { Cmd n; n.kind = Cmd::DRAW; n.first = (uint32_t)(verts.size() / 4); n.scissor = scissor; cmds.push_back(n); c = &cmds.back(); }
  if (set) c->set = set;
  c->count++;
  verts.resize(verts.size() + 4);
  return &verts[verts.size() - 4];
}
// Corners: top left, top right, bottom left, bottom right (the index buffer's order).
static void quad(VkDescriptorSet set, float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t color, uint32_t border, const float rc[4], float radius, float bw, int mode) {
  Vertex* v = addQuad(set);
  for (int i = 0; i < 4; i++) {
    const float px = i & 1 ? x + w : x, py = i & 2 ? y + h : y;
    v[i] = Vertex{{px / targetW * 2 - 1, py / targetH * 2 - 1, 0, 1}, {i & 1 ? u1 : u0, i & 2 ? v1 : v0}, color, border, {rc ? rc[0] : 0, rc ? rc[1] : 0, rc ? rc[2] : 0, rc ? rc[3] : 0}, {radius, bw, (float)mode, 1}};
  }
}

void clip(int x, int y, int w, int h) {
  if (w <= 0 || h <= 0) { noClip(); return; }
  const int x0 = std::max(0, (int)(x * US)), y0 = std::max(0, (int)(y * US));
  const int x1 = std::min((int)targetW, (int)(x * US) + (int)(w * US + 0.5f)), y1 = std::min((int)targetH, (int)(y * US) + (int)(h * US + 0.5f));
  scissor = {{x0, y0}, {(uint32_t)std::max(0, x1 - x0), (uint32_t)std::max(0, y1 - y0)}};
}
void noClip() { scissor = {{0, 0}, {targetW, targetH}}; }

void rect(float x, float y, float w, float h, Color fill, float radius, float border, Color bc) {
  if (w <= 0 || h <= 0) return;
  // To whole pixels: edges and borders that land between them come out soft or uneven.
  const float x2 = roundf((x + w) * US), y2 = roundf((y + h) * US);
  x = roundf(x * US); y = roundf(y * US); w = x2 - x; h = y2 - y;
  if (w <= 0 || h <= 0) return;
  radius *= US; border = border > 0 ? fmaxf(1.0f, roundf(border * US * borderScale)) : 0;
  float r = std::min(radius, std::min(w, h) / 2);
  if (squareCorners && r < std::min(w, h) / 2 - 0.5f) r = 0;  // (a theme's square corners; circles and pills stay round)
  const float rc[4] = {x, y, w, h};
  quad(VK_NULL_HANDLE, x - 1, y - 1, w + 2, h + 2, 0, 0, 0, 0, pack(fill, opacity), pack(bc, opacity), rc, r, border, M_RECT);
}

/* ---------------- Fonts ---------------- */
static FT_Library ft = NULL;
static FT_Face faces[3] = {NULL, NULL, NULL};
static std::vector<uint8_t> fontData[3];
// A theme's own font in place of the regular and bold ones (MONO stays); a pixel font (its outlines on a grid) is
// drawn without smoothing, at whole multiples of its grid. A character it lacks comes from the usual font.
static FT_Face altFaces[2] = {NULL, NULL};
static FT_Face fallbackFace = NULL;
static std::vector<uint8_t> fallbackData, altData[2];
static int altGridPx = 0;  // px per em at which one of its pixels is one screen pixel (0: not a pixel font)
static bool altNoBold = false;  // the font has no bold of its own: made from it (glyph)
static float fontScale = 1;
static bool fontSnap = true;
// Has the font this character? One mapped to an empty drawing (common in small home-made fonts) counts as missing.
static bool altHas(FT_Face face, uint32_t cp) {
  const FT_UInt g = FT_Get_Char_Index(face, cp);
  if (!g) return false;
  if (cp == ' ' || cp == 0xA0 || !FT_IS_SCALABLE(face)) return true;
  return FT_Load_Glyph(face, g, FT_LOAD_NO_SCALE) == 0 && (face->glyph->format != FT_GLYPH_FORMAT_OUTLINE || face->glyph->outline.n_points > 0);
}
static FT_Face faceFor(int font, uint32_t& cp, int& slot) {  // slot: 0-2 the usual fonts, 3-4 the theme's, 5 the fallback
  if (font < 2 && altFaces[font] && cp >= 'a' && cp <= 'z' && !altHas(altFaces[font], cp) && altHas(altFaces[font], cp - 32)) cp -= 32;  // (a font of capitals only)
  if (font < 2 && altFaces[font] && (cp == 0 || altHas(altFaces[font], cp))) { slot = font + 3; return altFaces[font]; }
  if (fallbackFace && cp && !FT_Get_Char_Index(faces[font], cp) && FT_Get_Char_Index(fallbackFace, cp)) { slot = 5; return fallbackFace; }
  slot = font; return faces[font];
}
static int sizePx(int slot, int px) {
  if (slot == 2) return px;
  int p = (int)(px * fontScale + 0.5f);
  if (slot >= 3 && slot <= 4 && altGridPx > 0 && fontSnap) p = std::max(altGridPx, (int)((float)p / altGridPx + 0.5f) * altGridPx);
  return p;
}
// Glyphs in pages: a full page starts another (what this frame drew keeps its place); past PAGE_MAX all start
// over at the next frame.
enum { ATLAS = 2048, PAGE_MAX = 4 };
struct Page { Tex tex; std::vector<uint8_t> px; int x = 0, y = 0, shelf = 0; int dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0; };  // d: the part to upload
static std::vector<std::unique_ptr<Page>> pages;
static bool pagesReset = false;
struct Glyph { float u0, v0, u1, v1; int w, h, left, top; float advance; Page* page; };
static std::map<uint64_t, Glyph> glyphs;

static void clearGlyphs() { glyphs.clear(); pagesReset = true; }
static Page* newPage() {
  auto p = std::make_unique<Page>();
  if (!texCreate(p->tex, ATLAS, ATLAS, VK_FORMAT_R8_UNORM, 1, VK_IMAGE_USAGE_TRANSFER_DST_BIT, S_LINEAR)) return nullptr;
  p->px.assign((size_t)ATLAS * ATLAS, 0);
  p->dx1 = p->dy1 = ATLAS;  // (all of it once: cleared)
  pages.push_back(std::move(p));
  return pages.back().get();
}
static bool readFile(const char* path, std::vector<uint8_t>& out) {
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END); const long n = ftell(f); fseek(f, 0, SEEK_SET);
  out.resize(n > 0 ? n : 0);
  const bool ok = n > 0 && fread(out.data(), 1, n, f) == (size_t)n;
  fclose(f);
  return ok;
}
static const Glyph& glyph(int font, int px, uint32_t cp) {
  const uint64_t key = ((uint64_t)font << 40) | ((uint64_t)px << 24) | cp | (italic ? (1ull << 56) : 0);  // (slanted glyphs kept apart)
  auto it = glyphs.find(key);
  if (it != glyphs.end()) return it->second;
  int slot; FT_Face const face = faceFor(font, cp, slot);
  static FT_Matrix shear = {0x10000, (FT_Fixed)(0.2126 * 0x10000), 0, 0x10000};  // tan 12 degrees: an italic from the upright font
  FT_Set_Transform(face, italic ? &shear : nullptr, nullptr);
  const bool mono = slot >= 3 && slot <= 4 && altGridPx > 0;  // (a pixel font: crisp)
  Glyph g{};
  FT_Set_Pixel_Sizes(face, 0, sizePx(slot, px));
  const bool embolden = slot == 4 && altNoBold;  // (a font without a bold of its own: its headings thickened)
  bool ok = FT_Load_Char(face, cp, embolden ? FT_LOAD_DEFAULT : mono ? (FT_LOAD_RENDER | FT_LOAD_TARGET_MONO | FT_LOAD_MONOCHROME) : FT_LOAD_RENDER) == 0;
  if (ok && embolden) { FT_GlyphSlot_Embolden(face->glyph); ok = FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL) == 0; }
  if (ok) {
    const FT_Bitmap& b = face->glyph->bitmap;
    g.left = face->glyph->bitmap_left; g.top = face->glyph->bitmap_top; g.advance = face->glyph->advance.x / 64.0f;
    const int w = (int)b.width, h = (int)b.rows;
    if (w > 0 && h > 0 && w < ATLAS && h < ATLAS) {
      Page* p = pages.empty() ? newPage() : pages.back().get();
      if (p && p->x + w + 1 > ATLAS) { p->x = 0; p->y += p->shelf + 1; p->shelf = 0; }
      if (p && p->y + h + 1 > ATLAS) { p = newPage(); if (pages.size() >= PAGE_MAX) pagesReset = true; }
      if (p) {
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
          p->px[(size_t)(p->y + y) * ATLAS + p->x + x] = b.pixel_mode == FT_PIXEL_MODE_MONO ? ((b.buffer[y * b.pitch + x / 8] >> (7 - x % 8)) & 1 ? 255 : 0) : b.buffer[y * b.pitch + x];
        if (p->dx1 <= p->dx0) { p->dx0 = p->x; p->dy0 = p->y; p->dx1 = p->x + w; p->dy1 = p->y + h; }
        else { p->dx0 = std::min(p->dx0, p->x); p->dy0 = std::min(p->dy0, p->y); p->dx1 = std::max(p->dx1, p->x + w); p->dy1 = std::max(p->dy1, p->y + h); }
        g.w = w; g.h = h; g.page = p;
        g.u0 = p->x / (float)ATLAS; g.v0 = p->y / (float)ATLAS; g.u1 = (p->x + w) / (float)ATLAS; g.v1 = (p->y + h) / (float)ATLAS;
        p->x += w + 1; p->shelf = std::max(p->shelf, h);
      }
    }
  }
  return glyphs.emplace(key, g).first->second;
}
static uint32_t nextCodepoint(const std::string& s, size_t& i) {
  const unsigned char c = s[i++];
  if (c < 0x80) return c;
  int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
  uint32_t cp = c & (0x3F >> extra);
  while (extra-- > 0 && i < s.size()) cp = (cp << 6) | (s[i++] & 0x3F);
  return cp;
}
float textWidth(const std::string& s, float size, Font f) {
  const int px = (int)(size * US + 0.5f); float w = 0;
  for (size_t i = 0; i < s.size();) w += glyph(f, px, nextCodepoint(s, i)).advance;
  return w / US;
}
static float baselineOf(float size, int px, Font f) {  // from the line box's top, in pixels
  int slot; uint32_t none = 0; FT_Face face = faceFor(f, none, slot);
  FT_Set_Pixel_Sizes(face, 0, sizePx(slot, px));
  const float ascender = face->size->metrics.ascender / 64.0f, descender = -face->size->metrics.descender / 64.0f;
  return (size * 1.25f - (ascender + descender)) / 2 + ascender;
}
void textInk(const std::string& s, float size, Font f, float& x0, float& y0, float& x1, float& y1) {
  const float S = size * US;
  const int px = (int)(S + 0.5f);
  const float baseline = baselineOf(S, px, f);
  float pen = 0, ax0 = 1e9f, ay0 = 1e9f, ax1 = -1e9f, ay1 = -1e9f;
  for (size_t i = 0; i < s.size();) {
    const Glyph& g = glyph(f, px, nextCodepoint(s, i));
    if (g.w > 0) {
      ax0 = std::min(ax0, pen + g.left); ax1 = std::max(ax1, pen + g.left + g.w);
      ay0 = std::min(ay0, baseline - g.top); ay1 = std::max(ay1, baseline - g.top + g.h);
    }
    pen += g.advance;
  }
  if (ax0 > ax1) { ax0 = ax1 = pen / 2; ay0 = ay1 = baseline; }  // (nothing drawn: a point in the middle)
  x0 = ax0 / US; y0 = ay0 / US; x1 = ax1 / US; y1 = ay1 / US;
}
std::string ellipsize(const std::string& s, float width, float size, Font f) {
  if (textWidth(s, size, f) <= width) return s;
  std::string t = s;
  while (!t.empty()) {
    do t.pop_back(); while (!t.empty() && ((unsigned char)t.back() & 0xC0) == 0x80);
    if (textWidth(t + "...", size, f) <= width) return t + "...";
  }
  return "...";
}
// Draws s from this pen and baseline (pixels): its shadow (two layers down and right: dark behind light text,
// faintly light behind dark), then the text. Returns where the pen ends.
static float textAtPx(const std::string& s, float pen0, float baseline, int px, Color c, Font f) {
  static std::vector<std::pair<const Glyph*, float>> run;
  run.clear();
  float pen = pen0;
  for (size_t i = 0; i < s.size();) {
    const Glyph& g = glyph(f, px, nextCodepoint(s, i));  // (map entries stay where they are)
    if (g.w > 0) run.push_back({&g, pen});
    pen += g.advance;
  }
  auto layer = [&](float off, uint32_t color) {
    for (auto& r : run) { const Glyph& g = *r.first; quad(g.page->tex.set, r.second + g.left + off, baseline - g.top + off, (float)g.w, (float)g.h, g.u0, g.v0, g.u1, g.v1, color, 0, nullptr, 0, 0, M_TEXT); }
  };
  if (textShadow && c.a > 0.05f) {
    const bool dark = 0.299f * c.r + 0.587f * c.g + 0.114f * c.b > 0.45f;
    for (int off = 2; off >= 1; off--) {
      const float a = dark ? (off == 2 ? 0.55f : 0.7f) : (off == 2 ? 0.35f : 0.45f), v = dark ? 0 : 1;
      layer(std::max(1.0f, roundf(off * US / UI_SCALE)), pack(Color{v, v, v, a * c.a}, opacity));
    }
  }
  layer(0, pack(c, opacity));
  return pen;
}
// The ink box in pixels, from a whole-pixel pen and baseline (whole numbers: glyphs are bitmaps).
static void inkPx(const std::string& s, int px, Font f, float& x0, float& y0, float& x1, float& y1) {
  float pen = 0; x0 = y0 = 1e9f; x1 = y1 = -1e9f;
  for (size_t i = 0; i < s.size();) {
    const Glyph& g = glyph(f, px, nextCodepoint(s, i));
    if (g.w > 0) { x0 = std::min(x0, pen + g.left); x1 = std::max(x1, pen + g.left + g.w); y0 = std::min(y0, (float)-g.top); y1 = std::max(y1, (float)(g.h - g.top)); }
    pen += g.advance;
  }
  if (x0 > x1) { x0 = x1 = pen / 2; y0 = y1 = 0; }
}
// A button icon's letters: upright (unless the theme slants them), no shadow.
struct Upright { bool was = italic, sh = textShadow; Upright() { italic = italic && iconItalic; textShadow = false; } ~Upright() { italic = was; textShadow = sh; } };
void textCentered(const std::string& s, float mx, float my, float size, Color c, Font f) {
  Upright upright;
  const int px = (int)(size * US + 0.5f);
  float x0, y0, x1, y1; inkPx(s, px, f, x0, y0, x1, y1);
  textAtPx(s, roundf(mx * US - (x0 + x1) / 2), roundf(my * US - (y0 + y1) / 2), px, c, f);
}
void badge(const std::string& label, float x, float y, float w, float h, float radius, Color fill, float size, Color ink, Font f, float border, Color borderColor) {
  Upright upright;
  const int px = (int)(size * US + 0.5f);
  float x0, y0, x1, y1; inkPx(label, px, f, x0, y0, x1, y1);
  const int iw = (int)(x1 - x0), ih = (int)(y1 - y0);
  float X = roundf(x * US), Y = roundf(y * US), W = roundf(w * US), H = roundf(h * US);
  if (((int)W - iw) & 1) W -= 1;  // the same parity as the ink: an exact middle
  if (((int)H - ih) & 1) H -= 1;
  const float r = std::min(radius * US, std::min(W, H) / 2);
  rect(X / US, Y / US, W / US, H / US, fill, r / US, border, borderColor);
  textAtPx(label, X + (W - iw) / 2 - x0, Y + (H - ih) / 2 - y0, px, ink, f);
}
float text(const std::string& s, float x, float y, float size, Color c, Font f) {
  x *= US; y *= US; size *= US;
  const int px = (int)(size + 0.5f);
  const float baseline = (float)(int)(y + baselineOf(size, px, f) + 0.5f);
  return (textAtPx(s, (float)(int)(x + 0.5f), baseline, px, c, f) - x) / US;
}

static void setWeight(FT_Face f, int weight) {  // a variable font's weight axis (wght), if it has one
  FT_MM_Var* mm = nullptr;
  if (!weight || FT_Get_MM_Var(f, &mm)) return;
  std::vector<FT_Fixed> co(mm->num_axis);
  for (FT_UInt i = 0; i < mm->num_axis; i++) {
    co[i] = mm->axis[i].def;
    if (mm->axis[i].tag == FT_MAKE_TAG('w', 'g', 'h', 't')) co[i] = std::min(mm->axis[i].maximum, std::max(mm->axis[i].minimum, (FT_Fixed)weight << 16));
  }
  FT_Set_Var_Design_Coordinates(f, mm->num_axis, co.data());
  FT_Done_MM_Var(ft, mm);
}
static long gcdL(long a, long b) { while (b) { const long t = a % b; a = b; b = t; } return a; }
static int pixelGrid(FT_Face f) {  // a pixel font's grid in px per em (its outline points all on it), else 0
  long g = 0;
  for (const char* p = "HOgamQ8"; *p; p++) {
    if (FT_Load_Char(f, *p, FT_LOAD_NO_SCALE)) continue;
    const FT_Outline& o = f->glyph->outline;
    for (int i = 0; i < o.n_points; i++) { g = gcdL(g, labs(o.points[i].x)); g = gcdL(g, labs(o.points[i].y)); }
  }
  if (g <= 0 || f->units_per_EM % g) return 0;
  const int n = (int)(f->units_per_EM / g);
  return n >= 5 && n <= 32 ? n : 0;
}
bool setUiFont(const char* regular, const char* bold, int regularWeight, int boldWeight) {
  auto drop = [] { for (int i = 0; i < 2; i++) { if (altFaces[i]) FT_Done_Face(altFaces[i]); altFaces[i] = NULL; altData[i].clear(); } };
  drop();
  altGridPx = 0;
  clearGlyphs();
  if (!regular || !ft) return true;
  const char* files[2] = {regular, bold ? bold : regular};
  const int weights[2] = {regularWeight, boldWeight};
  altNoBold = (!bold || !strcmp(regular, bold)) && regularWeight == boldWeight;
  for (int i = 0; i < 2; i++) {
    if (!readFile(files[i], altData[i]) || FT_New_Memory_Face(ft, altData[i].data(), (FT_Long)altData[i].size(), 0, &altFaces[i])) { altFaces[i] = NULL; drop(); return false; }
    setWeight(altFaces[i], weights[i]);
  }
  altGridPx = pixelGrid(altFaces[0]);
  return true;
}
void setFontScale(float scale, bool snap) { if (scale != fontScale || snap != fontSnap) { fontScale = scale; fontSnap = snap; clearGlyphs(); } }
bool loadFallbackFont(const char* path) {
  if (fallbackFace) return true;
  if (!ft || !readFile(path, fallbackData) || FT_New_Memory_Face(ft, fallbackData.data(), (FT_Long)fallbackData.size(), 0, &fallbackFace)) { fallbackData.clear(); fallbackFace = NULL; return false; }
  clearGlyphs();
  return true;
}
static bool fontsLoad(std::string& error) {
  if (ft) return true;
  if (FT_Init_FreeType(&ft)) { ft = NULL; error = "FreeType init failed"; return false; }
  const char* files[3] = {"romfs:/Roboto-Regular.ttf", "romfs:/Roboto-Bold.ttf", "romfs:/SourceCodePro-Regular.ttf"};
  for (int i = 0; i < 3; i++)
    if (!readFile(files[i], fontData[i]) || FT_New_Memory_Face(ft, fontData[i].data(), (FT_Long)fontData[i].size(), 0, &faces[i])) { error = std::string("Font missing: ") + files[i]; return false; }
  return true;
}

/* ---------------- Images ---------------- */
struct Image { Tex tex; int w, h; };
struct Upload { VkImage img; Buffer buf; uint32_t w, h, mips; bool fresh; };  // fresh: nothing in it yet
static std::vector<Upload> uploads;
static void uploadAdd(Tex& t, const uint32_t* rgba) {
  Upload u{t.img, Buffer(), t.w, t.h, t.mips, !t.laid};
  const size_t n = (size_t)t.w * t.h * 4;
  if (!bufferCreate(u.buf, n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return;  // (out of memory: it stays as it was)
  if (rgba) memcpy(u.buf.map, rgba, n); else memset(u.buf.map, 0, n);
  t.laid = true;
  uploads.push_back(u);
}
static Image* imageMake(int w, int h, uint32_t mips, int sampler, const uint32_t* rgba) {
  Image* im = new Image{Tex(), w, h};
  if (attached && w > 0 && h > 0 && texCreate(im->tex, w, h, VK_FORMAT_R8G8B8A8_UNORM, mips, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, sampler)) {
    uploadAdd(im->tex, rgba);
    if (!im->tex.laid) texDestroy(im->tex);
  }
  return im;
}
Image* imageCreate(int w, int h) { return imageMake(w, h, 1, S_NEAREST, nullptr); }
Image* imageCreateSmooth(int w, int h, const uint32_t* rgba) {
  uint32_t mips = 1;
  while ((std::max(w, h) >> mips) > 0) mips++;
  return imageMake(w, h, mips, S_MIPMAP, rgba);
}
void imageUpload(Image* im, const uint32_t* rgba) { if (im && im->tex.img) uploadAdd(im->tex, rgba); }
void imageDraw(Image* im, float x, float y, float w, float h, float alpha) {
  if (!im || !im->tex.img) return;
  quad(im->tex.set, x * US, y * US, w * US, h * US, 0, 0, 1, 1, pack(Color{1, 1, 1, alpha}, opacity), 0, nullptr, 0, 0, M_IMAGE);
}
void imageDestroy(Image* im) {
  if (!im) return;
  for (size_t i = uploads.size(); i-- > 0;) if (im->tex.img && uploads[i].img == im->tex.img) { retire(uploads[i].buf); uploads.erase(uploads.begin() + i); }
  retire(im->tex);
  delete im;
}
int imageWidth(Image* im) { return im ? im->w : 0; }
int imageHeight(Image* im) { return im ? im->h : 0; }
float textureAnisotropy() { return maxAniso; }

/* ---------------- 3D box ---------------- */
// Corners in clip space with a real w, so the art is sampled in perspective; only the faces towards the viewer.
void box3D(Image* front, Image* back, Image* spine, float cx, float cy, float frontW, float frontH, float depth, float yawDeg, float pitchDeg, Color side) {
  const float W = frontW / 2, H = frontH / 2, D = depth / 2;
  const float yaw = yawDeg * 3.14159265f / 180, pitch = pitchDeg * 3.14159265f / 180;
  const float cyw = cosf(yaw), syw = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
  const float dist = std::max(frontW, frontH) * 3.2f;  // the eye: a mild perspective
  struct V { float x, y, z; };
  auto turn = [&](V v) {  // yaw around y, then pitch around x
    const V a{v.x * cyw + v.z * syw, v.y, -v.x * syw + v.z * cyw};
    return V{a.x, a.y * cp - a.z * sp, a.y * sp + a.z * cp};
  };
  struct Face { V c[4]; V n; Image* img; float dim; bool spine; };
  // The side image goes on the two edges along the box's length: top and bottom of a landscape box, left and right
  // of a portrait one. The other two are plain (`side`).
  const bool wide = frontW > frontH;
  Image* const lr = wide ? nullptr : spine;
  Image* const tb = wide ? spine : nullptr;
  const Face faces6[6] = {
      {{{-W, -H, D}, {W, -H, D}, {W, H, D}, {-W, H, D}}, {0, 0, 1}, front, 1.0f, false},
      {{{W, -H, -D}, {-W, -H, -D}, {-W, H, -D}, {W, H, -D}}, {0, 0, -1}, back, 0.95f, false},
      {{{W, -H, D}, {W, -H, -D}, {W, H, -D}, {W, H, D}}, {1, 0, 0}, lr, 1.0f, true},
      {{{-W, -H, -D}, {-W, -H, D}, {-W, H, D}, {-W, H, -D}}, {-1, 0, 0}, lr, 1.0f, true},
      {{{-W, -H, -D}, {W, -H, -D}, {W, -H, D}, {-W, -H, D}}, {0, -1, 0}, tb, 1.0f, true},
      {{{-W, H, D}, {W, H, D}, {W, H, -D}, {-W, H, -D}}, {0, 1, 0}, tb, 0.9f, true}};
  V light{-0.45f, -0.55f, 0.70f};
  { const float l = sqrtf(light.x * light.x + light.y * light.y + light.z * light.z); light = V{light.x / l, light.y / l, light.z / l}; }
  for (const Face& f : faces6) {
    const V n = turn(f.n), c0 = turn(f.c[0]);
    if (-c0.x * n.x - c0.y * n.y + (dist - c0.z) * n.z <= 0) continue;  // faces away from the eye
    const float lit = (0.5f + 0.5f * std::max(0.0f, n.x * light.x + n.y * light.y + n.z * light.z)) * f.dim;
    static const float UV[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}}, UV_TURNED[4][2] = {{0, 1}, {0, 0}, {1, 0}, {1, 1}};
    auto len = [](V a, V b) { return sqrtf((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); };
    const bool faceWide = len(f.c[0], f.c[1]) > len(f.c[0], f.c[3]);
    const bool useTex = f.img && f.img->tex.img;
    const bool turned = f.spine && useTex && (f.img->w > f.img->h) != faceWide;  // (its long edge across the face's)
    Vertex* v = addQuad(useTex ? f.img->tex.set : VK_NULL_HANDLE);
    static const int ORDER[4] = {0, 1, 3, 2};  // around the face -> the index buffer's order
    for (int i = 0; i < 4; i++) {
      const int k = ORDER[i];
      const V p = turn(f.c[k]);
      const float s = dist / (dist - p.z), w = (dist - p.z) / dist;
      const float* uv = turned ? UV_TURNED[k] : UV[k];
      v[i] = Vertex{{((cx + p.x * s) * US / targetW * 2 - 1) * w, ((cy + p.y * s) * US / targetH * 2 - 1) * w, 0, w}, {uv[0], uv[1]},
                    pack(useTex ? Color{1, 1, 1, 1} : side), 0, {0, 0, 0, 0}, {0, 0, (float)(useTex ? M_FACETEX : M_FACE), lit}};
    }
  }
}

/* ---------------- Copies of the screen ---------------- */
void blurBackdrop(float dim) {
  if (!canCopy) { rect(0, 0, UI_W, UI_H, Color{0, 0, 0, 1 - dim}); return; }  // (plain dimming)
  Cmd c; c.kind = Cmd::BLUR; c.dim = dim; c.alpha = opacity; cmds.push_back(c);
}
static bool snapHave = false, snapWanted = false;
static Tex snap;
bool snapshotTake() {
  snapshotFree();
  if (!canCopy) return false;
  Cmd c; c.kind = Cmd::TAKE; cmds.push_back(c);
  snapWanted = true;
  return true;
}
bool snapshotDraw() {
  if (!snapHave && !snapWanted) return false;
  Cmd c; c.kind = Cmd::KEPT; cmds.push_back(c);
  return true;
}
void snapshotFree() { retire(snap); snapHave = snapWanted = false; }

// A screenshot: copied to a buffer after the frame's drawing so far; once the GPU is done, a thread of its own
// writes the PNG (encoding takes a few hundred milliseconds).
static struct Shot { bool wanted = false; Buffer buf; uint64_t at = 0; uint32_t w = 0, h = 0; bool bgr = false; std::string path; } shot;
static Thread shotThread;
static bool shotThreadMade = false;
static std::atomic<bool> shotBusy{false};
static std::vector<uint8_t> shotPx;
static uint32_t shotW = 0, shotH = 0;
static std::string shotPath;
static void shotMain(void*) {
  png_image img; memset(&img, 0, sizeof img);
  img.version = PNG_IMAGE_VERSION; img.width = shotW; img.height = shotH; img.format = PNG_FORMAT_RGB;
  const std::string part = shotPath + ".part";  // (complete files only under the real name)
  if (png_image_write_to_file(&img, part.c_str(), 0, shotPx.data(), shotW * 3, NULL)) { remove(shotPath.c_str()); rename(part.c_str(), shotPath.c_str()); }
  else remove(part.c_str());
  std::vector<uint8_t>().swap(shotPx);
  shotBusy.store(false);
}
static void shotJoin() { if (shotThreadMade) { threadWaitForExit(&shotThread); threadClose(&shotThread); shotThreadMade = false; } }
bool screenshotBusy() { return shot.wanted || shot.buf.buf || shotBusy.load(); }
bool screenshot(const char* path, bool) {
  if (!canCopy || screenshotBusy()) return false;
  shotJoin();
  shot.wanted = true; shot.path = path;
  Cmd c; c.kind = Cmd::SHOT; cmds.push_back(c);
  return true;
}
static void shotPoll(bool now) {
  if (!shot.buf.buf || (!now && recNo < shot.at + VK_FRAMES)) return;
  const size_t n = (size_t)shot.w * shot.h;
  shotPx.resize(n * 3);
  std::vector<uint8_t> src(shot.buf.map, shot.buf.map + n * 4);  // (one read of the GPU's memory)
  for (size_t i = 0; i < n; i++) { shotPx[i * 3] = src[i * 4 + (shot.bgr ? 2 : 0)]; shotPx[i * 3 + 1] = src[i * 4 + 1]; shotPx[i * 3 + 2] = src[i * 4 + (shot.bgr ? 0 : 2)]; }
  bufferDestroy(shot.buf);
  shotW = shot.w; shotH = shot.h; shotPath = shot.path; shotBusy.store(true);
  if (!now && R_SUCCEEDED(threadCreate(&shotThread, shotMain, nullptr, nullptr, 0x10000, 0x3B, -2))) {
    if (R_SUCCEEDED(threadStart(&shotThread))) { shotThreadMade = true; return; }
    threadClose(&shotThread);
  }
  shotMain(nullptr);
}
bool screenshotThumbnail(const char*) { return false; }  // (save states: not on this core)

/* ---------------- Pipelines ---------------- */
static VkShaderModule uiVs, uiFs, blurVs, blurFs;
static VkPipeline uiPipe, copyPipe, blendPipe;  // copy: the blur's passes; blend: its result over the screen
static VkFormat pipeFmt = VK_FORMAT_UNDEFINED;
static Tex blurTex[2];
static const uint32_t BLUR_W = 480, BLUR_H = 270;
static Buffer indexBuf; static uint32_t indexQuads = 0;
static Buffer vertexBuf[VK_FRAMES];
static Buffer pageBuf[VK_FRAMES];
static Tex blank;  // what a batch of plain shapes samples
struct Push { float dir[2], gain, alpha; };

static VkShaderModule module(const uint32_t* code, size_t bytes) {
  VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  ci.codeSize = bytes; ci.pCode = code;
  VkShaderModule m = VK_NULL_HANDLE;
  return VK.vkCreateShaderModule(host.dev, &ci, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}
static VkPipeline pipeline(VkShaderModule vs, VkShaderModule fs, bool vertices, bool blend, VkFormat fmt) {
  VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
  st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs; st[0].pName = "main";
  st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";
  const VkVertexInputBindingDescription bind{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
  const VkVertexInputAttributeDescription at[6] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, pos)}, {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)},
      {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, color)}, {3, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, border)},
      {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, rect)}, {5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, param)}};
  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  if (vertices) { vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &bind; vi.vertexAttributeDescriptionCount = 6; vi.pVertexAttributeDescriptions = at; }
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vp.viewportCount = vp.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState ba{};
  ba.colorWriteMask = 0xF; ba.blendEnable = blend;
  ba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA; ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE; ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cb.attachmentCount = 1; cb.pAttachments = &ba;
  const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  ds.dynamicStateCount = 2; ds.pDynamicStates = dyn;
  VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  ri.colorAttachmentCount = 1; ri.pColorAttachmentFormats = &fmt;
  VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  gi.pNext = &ri; gi.stageCount = 2; gi.pStages = st; gi.pVertexInputState = &vi; gi.pInputAssemblyState = &ia; gi.pViewportState = &vp;
  gi.pRasterizationState = &rs; gi.pMultisampleState = &ms; gi.pColorBlendState = &cb; gi.pDynamicState = &ds; gi.layout = layout;
  VkPipeline p = VK_NULL_HANDLE;
  return VK.vkCreateGraphicsPipelines(host.dev, VK_NULL_HANDLE, 1, &gi, nullptr, &p) == VK_SUCCESS ? p : VK_NULL_HANDLE;
}
static void pipesDestroy() {
  for (VkPipeline* p : {&uiPipe, &copyPipe, &blendPipe}) { if (*p) VK.vkDestroyPipeline(host.dev, *p, nullptr); *p = VK_NULL_HANDLE; }
  pipeFmt = VK_FORMAT_UNDEFINED;
}
// The pipelines (and the blur's images) for the swapchain's format: made at its first frame.
static bool formatReady(VkFormat fmt) {
  if (fmt == pipeFmt) return uiPipe != VK_NULL_HANDLE;
  if (pipeFmt != VK_FORMAT_UNDEFINED) VK.vkDeviceWaitIdle(host.dev);  // (another format: never seen in practice)
  pipesDestroy();
  for (Tex& t : blurTex) texDestroy(t);
  pipeFmt = fmt;
  uiPipe = pipeline(uiVs, uiFs, true, true, fmt);
  copyPipe = pipeline(blurVs, blurFs, false, false, fmt);
  blendPipe = pipeline(blurVs, blurFs, false, true, fmt);
  for (Tex& t : blurTex) texCreate(t, BLUR_W, BLUR_H, fmt, 1, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, S_LINEAR);
  return uiPipe != VK_NULL_HANDLE;
}

bool vkAttach(const VkHost& h, std::string& error) {
  if (attached) return true;
  host = h;
  vkGetPhysicalDeviceMemoryProperties(host.phys, &memProps);
  VkPhysicalDeviceProperties pp;
  vkGetPhysicalDeviceProperties(host.phys, &pp);
  maxAniso = host.anisotropy ? std::min(16.0f, pp.limits.maxSamplerAnisotropy) : 0;
  if (!fontsLoad(error)) return false;
  for (int i = 0; i < S_COUNT; i++) {
    VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    ci.magFilter = ci.minFilter = i == S_NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    ci.mipmapMode = i == S_MIPMAP ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = ci.addressModeV = ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.maxLod = i == S_MIPMAP ? VK_LOD_CLAMP_NONE : 0;
    if (i == S_MIPMAP && maxAniso >= 2) { ci.anisotropyEnable = VK_TRUE; ci.maxAnisotropy = maxAniso; }
    if (VK.vkCreateSampler(host.dev, &ci, nullptr, &samplers[i]) != VK_SUCCESS) { error = "vkCreateSampler failed"; return false; }
  }
  const VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  di.bindingCount = 1; di.pBindings = &b;
  const VkPushConstantRange pc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
  VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  li.setLayoutCount = 1; li.pSetLayouts = &dsl; li.pushConstantRangeCount = 1; li.pPushConstantRanges = &pc;
  if (VK.vkCreateDescriptorSetLayout(host.dev, &di, nullptr, &dsl) != VK_SUCCESS || VK.vkCreatePipelineLayout(host.dev, &li, nullptr, &layout) != VK_SUCCESS) { error = "Vulkan layouts failed"; return false; }
  uiVs = module(SPV_UI_VERT, sizeof SPV_UI_VERT); uiFs = module(SPV_UI_FRAG, sizeof SPV_UI_FRAG);
  blurVs = module(SPV_BLUR_VERT, sizeof SPV_BLUR_VERT); blurFs = module(SPV_BLUR_FRAG, sizeof SPV_BLUR_FRAG);
  if (!uiVs || !uiFs || !blurVs || !blurFs) { error = "The interface's shaders failed"; return false; }
  attached = true;
  if (!texCreate(blank, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, 1, VK_IMAGE_USAGE_TRANSFER_DST_BIT, S_NEAREST)) { error = "No memory for textures"; attached = false; return false; }
  uploadAdd(blank, nullptr);
  noClip();
  return true;
}
void vkDetach() {
  if (!attached) return;
  shotPoll(true); shotJoin();
  freeRetired(true);
  for (Upload& u : uploads) bufferDestroy(u.buf);
  uploads.clear();
  glyphs.clear();
  for (auto& p : pages) texDestroy(p->tex);
  pages.clear(); pagesReset = false;
  texDestroy(snap); snapHave = snapWanted = false;
  texDestroy(blank); for (Tex& t : blurTex) texDestroy(t);
  pipesDestroy();
  bufferDestroy(indexBuf); indexQuads = 0;
  for (int i = 0; i < VK_FRAMES; i++) { bufferDestroy(vertexBuf[i]); bufferDestroy(pageBuf[i]); }
  for (VkShaderModule* m : {&uiVs, &uiFs, &blurVs, &blurFs}) { if (*m) VK.vkDestroyShaderModule(host.dev, *m, nullptr); *m = VK_NULL_HANDLE; }
  for (VkDescriptorPool p : pools) VK.vkDestroyDescriptorPool(host.dev, p, nullptr);
  pools.clear();
  VK.vkDestroyPipelineLayout(host.dev, layout, nullptr); layout = VK_NULL_HANDLE;
  VK.vkDestroyDescriptorSetLayout(host.dev, dsl, nullptr); dsl = VK_NULL_HANDLE;
  for (VkSampler& s : samplers) { VK.vkDestroySampler(host.dev, s, nullptr); s = VK_NULL_HANDLE; }
  attached = pending = false;
}
bool vkAttached() { return attached; }

/* ---------------- Frames ---------------- */
void vkTarget(uint32_t w, uint32_t h, bool copy) {
  if (!w || !h) return;
  canCopy = copy;
  if (w == targetW && h == targetH) return;
  targetW = w; targetH = h;
  US = UI_SCALE * (float)w / SCREEN_W;
  snapshotFree();
  clearGlyphs();  // (the text at its new size)
  noClip();
}
void beginFrame(Color clear) {
  verts.clear(); cmds.clear(); noClip();
  opacity = 1; pending = false; building = true;
  if (pagesReset) {
    pagesReset = false; glyphs.clear();
    for (auto& p : pages) retire(p->tex);
    pages.clear();
  }
  if (clear.a > 0) rect(0, 0, UI_W, UI_H, clear);
}
void endFrame(int) {
  building = false; pending = true;
  // FNV-1a over the content, by words
  uint64_t h = 0xcbf29ce484222325ull;
  auto mix = [&h](const void* p, size_t n) { const uint32_t* w = (const uint32_t*)p; for (size_t i = 0; i < n / 4; i++) h = (h ^ w[i]) * 0x100000001b3ull; };
  mix(verts.data(), verts.size() * sizeof(Vertex));
  for (const Cmd& c : cmds) { const uint64_t set = (uint64_t)c.set; mix(&set, 8); mix(&c.scissor, sizeof c.scissor); mix(&c.dim, 8); const uint32_t k = c.kind; mix(&k, 4); }
  frameHash = cmds.empty() ? 0 : h;
}
bool vkFramePending() { return pending; }
uint64_t vkFrameHash() { return frameHash; }
bool vkAnimating(bool withUploads) { return (withUploads && !uploads.empty()) || shot.wanted || shot.buf.buf || snapWanted; }

static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src, VkAccessFlags2 srcA, VkPipelineStageFlags2 dst, VkAccessFlags2 dstA, uint32_t mip = 0, uint32_t mips = VK_REMAINING_MIP_LEVELS) {
  VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  b.srcStageMask = src; b.srcAccessMask = srcA; b.dstStageMask = dst; b.dstAccessMask = dstA; b.oldLayout = from; b.newLayout = to;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = img; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, mips, 0, 1};
  VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b;
  VK.vkCmdPipelineBarrier2(cb, &d);
}
#define ST_FRAG VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT
#define ST_COPY VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT
#define ST_COLOR VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT
#define A_COLOR (VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT)
#define L_READ VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
#define L_SRC VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
#define L_DST VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
#define L_COLOR VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL

static void recordUploads(VkCommandBuffer cb) {
  for (Upload& u : uploads) {
    barrier(cb, u.img, u.fresh ? VK_IMAGE_LAYOUT_UNDEFINED : L_READ, L_DST, u.fresh ? ST_COPY : ST_FRAG, 0, ST_COPY, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy c{};
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; c.imageExtent = {u.w, u.h, 1};
    VK.vkCmdCopyBufferToImage(cb, u.buf.buf, u.img, L_DST, 1, &c);
    int32_t w = (int32_t)u.w, h = (int32_t)u.h;
    for (uint32_t m = 1; m < u.mips; m++) {  // each level from the one above
      barrier(cb, u.img, L_DST, L_SRC, ST_COPY, VK_ACCESS_2_TRANSFER_WRITE_BIT, ST_COPY, VK_ACCESS_2_TRANSFER_READ_BIT, m - 1, 1);
      const int32_t w2 = std::max(1, w / 2), h2 = std::max(1, h / 2);
      VkImageBlit b{};
      b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 0, 1}; b.srcOffsets[1] = {w, h, 1};
      b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1}; b.dstOffsets[1] = {w2, h2, 1};
      VK.vkCmdBlitImage(cb, u.img, L_SRC, u.img, L_DST, 1, &b, VK_FILTER_LINEAR);
      w = w2; h = h2;
    }
    if (u.mips > 1) barrier(cb, u.img, L_SRC, L_READ, ST_COPY, 0, ST_FRAG, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, 0, u.mips - 1);
    barrier(cb, u.img, L_DST, L_READ, ST_COPY, VK_ACCESS_2_TRANSFER_WRITE_BIT, ST_FRAG, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, u.mips - 1, 1);
    retire(u.buf);
  }
  uploads.clear();
}
static bool roomFor(Buffer& b, VkDeviceSize n, VkBufferUsageFlags usage) {
  if (b.size >= n) return true;
  retire(b);
  return bufferCreate(b, n + n / 2, usage);
}
static void recordGlyphs(VkCommandBuffer cb, int slot) {
  VkDeviceSize need = 0;
  for (auto& p : pages) if (p->dx1 > p->dx0) need += (((VkDeviceSize)(p->dx1 - p->dx0) * (p->dy1 - p->dy0)) + 3) & ~3ull;
  if (!need || !roomFor(pageBuf[slot], need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return;
  VkDeviceSize at = 0;
  for (auto& p : pages) {
    if (p->dx1 <= p->dx0) continue;
    const int w = p->dx1 - p->dx0, h = p->dy1 - p->dy0;
    for (int y = 0; y < h; y++) memcpy(pageBuf[slot].map + at + (size_t)y * w, &p->px[(size_t)(p->dy0 + y) * ATLAS + p->dx0], w);
    barrier(cb, p->tex.img, p->tex.laid ? L_READ : VK_IMAGE_LAYOUT_UNDEFINED, L_DST, p->tex.laid ? ST_FRAG : ST_COPY, 0, ST_COPY, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy c{};
    c.bufferOffset = at; c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageOffset = {p->dx0, p->dy0, 0}; c.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
    VK.vkCmdCopyBufferToImage(cb, pageBuf[slot].buf, p->tex.img, L_DST, 1, &c);
    barrier(cb, p->tex.img, L_DST, L_READ, ST_COPY, VK_ACCESS_2_TRANSFER_WRITE_BIT, ST_FRAG, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    p->tex.laid = true;
    p->dx0 = p->dy0 = p->dx1 = p->dy1 = 0;
    at += (((VkDeviceSize)w * h) + 3) & ~3ull;
  }
}
static void renderingBegin(VkCommandBuffer cb, VkImageView view, uint32_t w, uint32_t h, bool keep) {
  VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  a.imageView = view; a.imageLayout = L_COLOR; a.loadOp = keep ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE; a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
  r.renderArea = {{0, 0}, {w, h}}; r.layerCount = 1; r.colorAttachmentCount = 1; r.pColorAttachments = &a;
  VK.vkCmdBeginRendering(cb, &r);
  const VkViewport vp{0, 0, (float)w, (float)h, 0, 1};
  const VkRect2D sc{{0, 0}, {w, h}};
  VK.vkCmdSetViewport(cb, 0, 1, &vp); VK.vkCmdSetScissor(cb, 0, 1, &sc);
}
static void blurDraw(VkCommandBuffer cb, VkPipeline p, const Tex& t, float dx, float dy, float gain, float alpha) {
  const Push pc{{dx, dy}, gain, alpha};
  VK.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
  VK.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &t.set, 0, nullptr);
  VK.vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
  VK.vkCmdDraw(cb, 3, 1, 0, 0);
}
// The screen so far into t (scaled), t then readable by shaders; the screen as it was.
static void screenInto(const VkFrame& f, Tex& t) {
  barrier(f.cb, f.image, L_COLOR, L_SRC, ST_COLOR, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, ST_COPY, VK_ACCESS_2_TRANSFER_READ_BIT);
  barrier(f.cb, t.img, VK_IMAGE_LAYOUT_UNDEFINED, L_DST, ST_FRAG | ST_COLOR, 0, ST_COPY, VK_ACCESS_2_TRANSFER_WRITE_BIT);
  VkImageBlit b{};
  b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  b.srcOffsets[1] = {(int32_t)f.w, (int32_t)f.h, 1}; b.dstOffsets[1] = {(int32_t)t.w, (int32_t)t.h, 1};
  VK.vkCmdBlitImage(f.cb, f.image, L_SRC, t.img, L_DST, 1, &b, VK_FILTER_LINEAR);
  barrier(f.cb, t.img, L_DST, L_READ, ST_COPY, VK_ACCESS_2_TRANSFER_WRITE_BIT, ST_FRAG, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
  barrier(f.cb, f.image, L_SRC, L_COLOR, ST_COPY, 0, ST_COLOR, A_COLOR);
}

void vkRecord(const VkFrame& f) {
  if (!attached) return;
  recNo++;
  freeRetired(false);
  shotPoll(false);
  const int slot = (int)(recNo % VK_FRAMES);
  recordUploads(f.cb);
  if (!pending || cmds.empty() || !formatReady(f.format) || f.w != targetW || f.h != targetH) { pending = false; return; }
  pending = false;
  recordGlyphs(f.cb, slot);
  const uint32_t quads = (uint32_t)(verts.size() / 4);
  if (quads) {
    if (!roomFor(vertexBuf[slot], verts.size() * sizeof(Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) return;
    memcpy(vertexBuf[slot].map, verts.data(), verts.size() * sizeof(Vertex));
  }
  if (quads > indexQuads) {
    const uint32_t n = std::max(4096u, quads * 2);
    retire(indexBuf);
    if (!bufferCreate(indexBuf, (VkDeviceSize)n * 6 * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT)) { indexQuads = 0; return; }
    uint32_t* ix = (uint32_t*)indexBuf.map;
    for (uint32_t q = 0; q < n; q++) for (uint32_t k : {0u, 1u, 2u, 1u, 3u, 2u}) *ix++ = q * 4 + k;
    indexQuads = n;
  }
  bool open = false, bound = false;
  auto begin = [&] { if (!open) { renderingBegin(f.cb, f.view, f.w, f.h, true); open = true; bound = false; } };
  auto end = [&] { if (open) { VK.vkCmdEndRendering(f.cb); open = false; } };
  for (const Cmd& c : cmds) switch (c.kind) {
    case Cmd::DRAW: {
      if (!c.scissor.extent.width || !c.scissor.extent.height) break;
      begin();
      if (!bound) {
        const VkDeviceSize zero = 0;
        VK.vkCmdBindPipeline(f.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, uiPipe);
        VK.vkCmdBindVertexBuffers(f.cb, 0, 1, &vertexBuf[slot].buf, &zero);
        VK.vkCmdBindIndexBuffer(f.cb, indexBuf.buf, 0, VK_INDEX_TYPE_UINT32);
        bound = true;
      }
      const VkDescriptorSet set = c.set ? c.set : blank.set;
      VK.vkCmdBindDescriptorSets(f.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
      VK.vkCmdSetScissor(f.cb, 0, 1, &c.scissor);
      VK.vkCmdDrawIndexed(f.cb, c.count * 6, 1, c.first * 6, 0, 0);
      break;
    }
    case Cmd::BLUR: {
      if (!blurTex[0].img || !blurTex[1].img || !copyPipe || !blendPipe) break;
      end();
      screenInto(f, blurTex[0]);
      for (int pass = 0; pass < 4; pass++) {  // across, down, across, down, at a quarter of the size
        const Tex &from = blurTex[pass & 1], &to = blurTex[(pass & 1) ^ 1];
        barrier(f.cb, to.img, VK_IMAGE_LAYOUT_UNDEFINED, L_COLOR, ST_FRAG, 0, ST_COLOR, A_COLOR);
        renderingBegin(f.cb, to.view, BLUR_W, BLUR_H, false);
        blurDraw(f.cb, copyPipe, from, pass & 1 ? 0 : 1.0f / BLUR_W, pass & 1 ? 1.0f / BLUR_H : 0, 1, 1);
        VK.vkCmdEndRendering(f.cb);
        barrier(f.cb, to.img, L_COLOR, L_READ, ST_COLOR, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, ST_FRAG, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
      }
      begin();
      blurDraw(f.cb, blendPipe, blurTex[0], 0, 0, c.dim, c.alpha);
      bound = false;
      break;
    }
    case Cmd::TAKE:
      end();
      retire(snap); snapHave = snapWanted = false;
      if (texCreate(snap, f.w, f.h, f.format, 1, VK_IMAGE_USAGE_TRANSFER_DST_BIT, S_LINEAR)) { screenInto(f, snap); snapHave = true; }
      break;
    case Cmd::KEPT:
      begin();
      if (snapHave && blendPipe) { blurDraw(f.cb, blendPipe, snap, 0, 0, 1, 1); bound = false; }
      break;
    case Cmd::SHOT: {
      if (!shot.wanted) break;
      end();
      shot.wanted = false;
      if (!bufferCreate(shot.buf, (VkDeviceSize)f.w * f.h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) break;
      shot.at = recNo; shot.w = f.w; shot.h = f.h; shot.bgr = f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_SRGB;
      barrier(f.cb, f.image, L_COLOR, L_SRC, ST_COLOR, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, ST_COPY, VK_ACCESS_2_TRANSFER_READ_BIT);
      VkBufferImageCopy b{};
      b.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; b.imageExtent = {f.w, f.h, 1};
      VK.vkCmdCopyImageToBuffer(f.cb, f.image, L_SRC, shot.buf.buf, 1, &b);
      VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
      mb.srcStageMask = ST_COPY; mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT; mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT; mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
      VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
      d.memoryBarrierCount = 1; d.pMemoryBarriers = &mb;
      VK.vkCmdPipelineBarrier2(f.cb, &d);
      barrier(f.cb, f.image, L_SRC, L_COLOR, ST_COPY, 0, ST_COLOR, A_COLOR);
      break;
    }
  }
  end();
}

/* ---------------- The rest of SW2UI's drawing API ---------------- */
void waitPrevious() {}
int generation() { return 0; }  // (the device lives as long as the app)
bool windowHeld() { return true; }

}  // namespace gfx
