// The front end (ui/) on a PC, without a Switch or a game: an offscreen Vulkan picture (lavapipe is enough), a
// scripted controller, and stand-ins for the video side, the mods and the core. run.sh makes its folders.
//
//   harness <width> <height> <script>
//
// The script's words, in order: a button (A B X Y L R ZL ZR PLUS MINUS UP DOWN LEFT RIGHT MENU), wN (wait N
// ms), touch=x,y (a tap, in the interface's 1280 x 720), shot=name (name.png), opt=N:V (option N of front.h set to V), every=N (a new game
// picture each N presents), speed=N (what moves in it: N times as far a picture, from the start again), burst=name:N (N presents in a row, name0.png on), play (skip to the game when one was chosen), end.
#define VOLK_IMPLEMENTATION
#include <volk.h>
#include <math.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "front.h"
#include "front_vk.h"
#include "uigfx_vk.h"
#include "native/core/cheats.h"
#include "native/core/nc.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#include "stb_image_write.h"
using std::string;

#define CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s: %d\n", #x, r_); exit(2); } } while (0)

static uint32_t W = 1280, H = 720;
static VkInstance inst; static VkPhysicalDevice phys; static VkDevice dev; static VkQueue queue;
static VolkDeviceTable T;
static VkImage img; static VkImageView view; static VkBuffer readBuf; static VkDeviceMemory imgMem, readMem; static uint8_t* pixels;
static VkCommandPool pool; static VkCommandBuffer cbs[3]; static VkFence fences[3]; static unsigned frameNo = 0;
static bool inGame = false;
static int opts[SW2_OPT_COUNT] = {2, 3, 1, 1, 1, 0, 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1};
static int frameScale = 1, frameEvery = 2;
static float gameSpeed = 1, gameMoved = 0;
static string burstName; static int burstLeft = 0, burstAt = 0;

/* ---- the script ---- */
static std::vector<string> steps; static size_t stepAt = 0; static double stepStart = -1; static string shotWanted;
static float touchX = 0, touchY = 0; static bool touching = false; static u64 held = 0; static bool ended = false;
static double ms() { return armGetSystemTick() / 1e6; }
static u64 keyBit(const string& s) {
  static const struct { const char* n; u64 b; } K[] = {{"A", HidNpadButton_A}, {"B", HidNpadButton_B}, {"X", HidNpadButton_X}, {"Y", HidNpadButton_Y}, {"L", HidNpadButton_L}, {"R", HidNpadButton_R},
      {"ZL", HidNpadButton_ZL}, {"ZR", HidNpadButton_ZR}, {"PLUS", HidNpadButton_Plus}, {"MINUS", HidNpadButton_Minus}, {"UP", HidNpadButton_Up}, {"DOWN", HidNpadButton_Down},
      {"LEFT", HidNpadButton_Left}, {"RIGHT", HidNpadButton_Right}, {"LS", HidNpadButton_StickL}, {"RS", HidNpadButton_StickR},
      {"MENU", (u64)HidNpadButton_L | HidNpadButton_R | HidNpadButton_StickL | HidNpadButton_StickR | HidNpadButton_ZL | HidNpadButton_ZR}};
  for (auto& k : K) if (s == k.n) return k.b;
  return 0;
}
static void scriptStep() {
  if (stepAt >= steps.size()) { ended = true; return; }
  const string& s = steps[stepAt]; const double t = ms();
  if (stepStart < 0) {
    stepStart = t;
    if (s.rfind("shot=", 0) == 0) shotWanted = s.substr(5);
    else if (s.rfind("opt=", 0) == 0) { int id = 0, v = 0; sscanf(s.c_str() + 4, "%d:%d", &id, &v); opts[id] = v; }
    else if (s.rfind("burst=", 0) == 0) { const size_t k = s.find(':'); burstName = s.substr(6, k - 6); burstLeft = atoi(s.c_str() + k + 1); burstAt = 0; }
    else if (s.rfind("every=", 0) == 0) frameEvery = atoi(s.c_str() + 6);
    else if (s.rfind("speed=", 0) == 0) { gameSpeed = (float)atof(s.c_str() + 6); gameMoved = 0; }
    else if (s.rfind("touch=", 0) == 0) { sscanf(s.c_str() + 6, "%f,%f", &touchX, &touchY); touching = true; }
    else if (s[0] != 'w' && s != "play" && s != "end" && !(held = keyBit(s))) { fprintf(stderr, "unknown step %s\n", s.c_str()); exit(2); }
  }
  bool next = false;
  if (s[0] == 'w') next = t - stepStart >= atof(s.c_str() + 1);
  else if (s == "end") { ended = true; return; }
  else if (s == "play") next = inGame;
  else if (s.rfind("opt=", 0) == 0 || s.rfind("every=", 0) == 0 || s.rfind("speed=", 0) == 0) next = true;
  else if (s.rfind("burst=", 0) == 0) next = burstLeft == 0;
  else if (s.rfind("shot=", 0) == 0) next = shotWanted.empty();
  else { if (t - stepStart >= 60) { held = 0; touching = false; } next = t - stepStart >= 130; }
  if (next) { stepAt++; stepStart = -1; }
}
extern "C" void shim_pad(PadState* p) {
  if (p->player) { p->cur = 0; p->style = 0; return; }
  scriptStep();
  if (ended && !inGame) { vkDeviceWaitIdle(dev); sw2_front_close(); exit(0); }
  p->cur = held; p->style = HidNpadStyleTag_NpadFullKey;
}
extern "C" int shim_touch(float* x, float* y) { *x = touchX; *y = touchY; return touching; }

/* ---- the picture ---- */
static uint32_t memType(uint32_t bits, VkMemoryPropertyFlags f) {
  VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(phys, &mp);
  for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & f) == f) return i;
  exit(2);
}
static void makeDevice() {
  CHECK(volkInitialize());
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ii.pApplicationInfo = &ai;
  static const char* layer = "VK_LAYER_KHRONOS_validation"; if (getenv("VALIDATE")) { ii.enabledLayerCount = 1; ii.ppEnabledLayerNames = &layer; }
  CHECK(vkCreateInstance(&ii, nullptr, &inst)); volkLoadInstance(inst);
  uint32_t n = 1; vkEnumeratePhysicalDevices(inst, &n, &phys);
  if (!n) { fprintf(stderr, "no GPU\n"); exit(2); }
  VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES}; f13.dynamicRendering = f13.synchronization2 = VK_TRUE;
  VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}; f2.pNext = &f13; f2.features.samplerAnisotropy = VK_TRUE;
  const float prio = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueCount = 1; qi.pQueuePriorities = &prio;
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.pNext = &f2; di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi;
  CHECK(vkCreateDevice(phys, &di, nullptr, &dev)); volkLoadDevice(dev); volkLoadDeviceTable(&T, dev);
  vkGetDeviceQueue(dev, 0, 0, &queue);
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM; ci.extent = {W, H, 1}; ci.mipLevels = ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  CHECK(vkCreateImage(dev, &ci, nullptr, &img));
  VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, img, &mr);
  VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ma.allocationSize = mr.size; ma.memoryTypeIndex = memType(mr.memoryTypeBits, 0);
  CHECK(vkAllocateMemory(dev, &ma, nullptr, &imgMem)); CHECK(vkBindImageMemory(dev, img, imgMem, 0));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ci.format; vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  CHECK(vkCreateImageView(dev, &vi, nullptr, &view));
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = (VkDeviceSize)W * H * 4; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  CHECK(vkCreateBuffer(dev, &bi, nullptr, &readBuf)); vkGetBufferMemoryRequirements(dev, readBuf, &mr);
  ma.allocationSize = mr.size; ma.memoryTypeIndex = memType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  CHECK(vkAllocateMemory(dev, &ma, nullptr, &readMem)); CHECK(vkBindBufferMemory(dev, readBuf, readMem, 0)); CHECK(vkMapMemory(dev, readMem, 0, VK_WHOLE_SIZE, 0, (void**)&pixels));
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; CHECK(vkCreateCommandPool(dev, &pi, nullptr, &pool));
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = pool; ca.commandBufferCount = 3; CHECK(vkAllocateCommandBuffers(dev, &ca, cbs));
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; fi.flags = VK_FENCE_CREATE_SIGNALED_BIT; for (auto& f : fences) CHECK(vkCreateFence(dev, &fi, nullptr, &f));
}
static void barrier(VkCommandBuffer cb, VkImageLayout from, VkImageLayout to) {
  VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}; b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT; b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT; b.oldLayout = from; b.newLayout = to; b.image = img;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b; vkCmdPipelineBarrier2(cb, &d);
}
// The "game": a 640 x 480 scene (times the resolution scale) with hard edges, thin lines, a gradient and things that
// move, a new picture every frameEvery presents. One image a present in flight.
struct GameImage { VkImage img; VkImageView view; VkDeviceMemory mem, bufMem; VkBuffer buf; uint8_t* px; uint32_t w, h; };
static GameImage game[3]; static int gameAt = -1; static uint64_t gameSerial = 0;
static void gamePaint(uint8_t* o, uint32_t w, uint32_t h, float s, float t) {
  for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++, o += 4) {
    const float X = (x + 0.5f) / s, Y = (y + 0.5f) / s;
    float r = 0.25f + Y / 1600, g = 0.4f + Y / 1200, b = 0.75f - Y / 1400;                         // sky
    const float hill = 300 + 40 * sinf((X + t * 2) * 0.012f) + 18 * sinf((X + t * 2) * 0.041f);
    if (Y > hill) { const bool c = ((int)floorf((X + t * 2) / 32) + (int)floorf(Y / 32)) & 1; r = c ? 0.22f : 0.3f; g = c ? 0.42f : 0.5f; b = 0.18f; }
    const float dx = X - 200 - 3 * fmodf(t, 80), dy = Y - 180, d = sqrtf(dx * dx + dy * dy);
    if (d < 60) { const float l = 1 - d / 90; r = 0.95f * l + 0.05f; g = 0.45f * l; b = 0.15f * l; }  // a ball, moving right
    if (fabsf((X - 420) * 0.35f - (Y - 60)) < 1.2f || fabsf((X - 420) * 1.9f - (Y - 60)) < 2) r = g = b = 0.95f;  // thin lines
    const float px = X - 480, py = Y - 230;
    if (py > 0 && py < 150 && fabsf(px) < py * 0.55f) { r = 0.6f; g = 0.62f; b = 0.68f; if (fabsf(px) < py * 0.2f) r = g = b = 0.2f; }
    if (Y > 420 && Y < 440 && X > 40 && X < 240) { r = X - 40 < 140 ? 0.2f : 0.1f; g = X - 40 < 140 ? 0.8f : 0.1f; b = 0.9f; }  // a HUD bar
    if (X < 6 || Y < 6 || X > 634 || Y > 474) { r = 1; g = 0.1f; b = 0.1f; }                         // the frame's edge
    o[0] = (uint8_t)(255 * fminf(1, r)); o[1] = (uint8_t)(255 * fminf(1, g)); o[2] = (uint8_t)(255 * fminf(1, b)); o[3] = 255;
  }
}
static void gameStep(VkCommandBuffer cb) {
  static unsigned n = 0;
  if (n++ % frameEvery && gameAt >= 0) return;
  gameAt = (gameAt + 1) % 3; gameSerial++; frameScale = opts[SW2_OPT_RESOLUTION] + 1;
  GameImage& f = game[gameAt];
  const uint32_t w = 640 * frameScale, h = 480 * frameScale;
  if (f.w != w || f.h != h) {
    vkDeviceWaitIdle(dev);
    if (f.w) { vkDestroyImageView(dev, f.view, nullptr); vkDestroyImage(dev, f.img, nullptr); vkFreeMemory(dev, f.mem, nullptr); vkDestroyBuffer(dev, f.buf, nullptr); vkFreeMemory(dev, f.bufMem, nullptr); }
    f.w = w; f.h = h;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM; ci.extent = {w, h, 1}; ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; CHECK(vkCreateImage(dev, &ci, nullptr, &f.img));
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, f.img, &mr);
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ma.allocationSize = mr.size; ma.memoryTypeIndex = memType(mr.memoryTypeBits, 0);
    CHECK(vkAllocateMemory(dev, &ma, nullptr, &f.mem)); CHECK(vkBindImageMemory(dev, f.img, f.mem, 0));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = f.img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ci.format; vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    CHECK(vkCreateImageView(dev, &vi, nullptr, &f.view));
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = (VkDeviceSize)w * h * 4; bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    CHECK(vkCreateBuffer(dev, &bi, nullptr, &f.buf)); vkGetBufferMemoryRequirements(dev, f.buf, &mr);
    ma.allocationSize = mr.size; ma.memoryTypeIndex = memType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkAllocateMemory(dev, &ma, nullptr, &f.bufMem)); CHECK(vkBindBufferMemory(dev, f.buf, f.bufMem, 0)); CHECK(vkMapMemory(dev, f.bufMem, 0, VK_WHOLE_SIZE, 0, (void**)&f.px));
  }
  gamePaint(f.px, w, h, (float)frameScale, gameMoved); gameMoved += gameSpeed;
  const auto move = [&](VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}; b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT; b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT; b.oldLayout = from; b.newLayout = to; b.image = f.img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b; vkCmdPipelineBarrier2(cb, &d); };
  move(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkBufferImageCopy c{}; c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; c.imageExtent = {w, h, 1};
  vkCmdCopyBufferToImage(cb, f.buf, f.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
  move(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}
// One present, as hle_present_end makes it: the "game" (with the picture's options, or plain stripes when none is
// on: that pass is the presenter's own) or black, then the front end over it.
extern "C" void sw2_video_ui_present(void) {
  const unsigned s = frameNo++ % 3; VkCommandBuffer cb = cbs[s];
  CHECK(vkWaitForFences(dev, 1, &fences[s], VK_TRUE, UINT64_MAX)); vkResetFences(dev, 1, &fences[s]);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CHECK(vkBeginCommandBuffer(cb, &bi));
  bool drawn = false;
  if (inGame) {
    static uint8_t ramp[3][256]; for (int i = 0; i < 768; i++) ramp[i / 256][i % 256] = (uint8_t)(i % 256);
    gameStep(cb);
    const Sw2Picture p{cb, img, view, VK_FORMAT_R8G8B8A8_UNORM, W, H, game[gameAt].view, game[gameAt].w, game[gameAt].h, gameSerial, ramp, 1, s};
    drawn = sw2_picture_record(&p);
  }
  if (!drawn) {
  barrier(cb, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}; a.imageView = view; a.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO}; r.renderArea = {{0, 0}, {W, H}}; r.layerCount = 1; r.colorAttachmentCount = 1; r.pColorAttachments = &a;
  vkCmdBeginRendering(cb, &r);
  if (inGame) for (uint32_t i = 0; i < 16; i++) {
    VkClearAttachment c{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}}; const float k = i / 15.0f; c.clearValue.color = {{0.15f + 0.5f * k, 0.45f, 0.75f - 0.5f * k, 1}};
    VkClearRect q{{{(int32_t)(W * i / 16), (int32_t)(i % 2 * H / 8)}, {W / 16, H * 7 / 8}}, 0, 1}; vkCmdClearAttachments(cb, 1, &c, 1, &q);
  }
  vkCmdEndRendering(cb);
  }
  sw2_front_record(cb, img, view, VK_FORMAT_R8G8B8A8_UNORM, W, H);
  if (burstLeft > 0) { shotWanted = burstName + std::to_string(burstAt++); burstLeft--; }
  const bool shot = !shotWanted.empty();
  if (shot) {
    barrier(cb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c{}; c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; c.imageExtent = {W, H, 1};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readBuf, 1, &c);
  }
  CHECK(vkEndCommandBuffer(cb));
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cb; CHECK(vkQueueSubmit(queue, 1, &si, fences[s]));
  if (shot) {
    CHECK(vkWaitForFences(dev, 1, &fences[s], VK_TRUE, UINT64_MAX));
    for (size_t i = 3; i < (size_t)W * H * 4; i += 4) pixels[i] = 255;
    stbi_write_png((shotWanted + ".png").c_str(), (int)W, (int)H, 4, pixels, (int)W * 4); printf("%s\n", shotWanted.c_str()); shotWanted.clear();
  }
  svcSleepThread(8000000);
}

/* ---- the video side ---- */
extern "C" {
float sw2_video_aspect(uint32_t fw, uint32_t) { const int a = opts[SW2_OPT_ASPECT]; return a == 2 || (!a && fw % 720 == 0) ? 16 / 9.0f : a == 3 ? 0 : 4 / 3.0f; }
int sw2_video_scale(void) { return frameScale; }
bool sw2_video_motion_ready(bool* docked) { *docked = !getenv("HANDHELD"); return !getenv("NO120"); }
int sw2_opt_get(int id) { return opts[id]; }
void sw2_opt_set(int id, int v) { opts[id] = v; }
void sw2_opt_save(const int*) {}
bool sw2_video_ui_host(Sw2UiHost* h) { *h = {phys, dev, &T, true}; return true; }
bool sw2_video_ui_target(uint32_t* w, uint32_t* h, bool* c) { *w = W; *h = H; *c = !getenv("NOCOPY"); return true; }
void sw2_video_stats_text(int level, char* o, size_t n) {
  snprintf(o, n, level == 1 ? "60 FPS" : "60 FPS  1%% low 52.4\nSpeed 100%%  Presents 120\nCPU 82%%  GPU 41%%\n640 x 480, 120 Hz VRR"); }
int sw2_video_frame_times(unsigned* seq, float* out, int max) { (void)max; ++*seq; out[0] = 16.7f + 6 * sinf(*seq * 0.13f) * (*seq % 40 < 3); return 1; }
static uint32_t compiled = 0;
void sw2_video_precompile(uint32_t* d, uint32_t* t) { *d = compiled; *t = 92; }
bool sw2_video_can_120(bool) { return !getenv("NO120"); }
static bool modOn[2] = {true, false};
unsigned sw2_mods_count(void) { return 2; }
const char* sw2_mods_name(unsigned i) { return i ? "Sharper reticle" : "120 FPS"; }
bool sw2_mods_on(unsigned i) { return modOn[i]; }
void sw2_mods_toggle(unsigned i) { modOn[i] = !modOn[i]; }
// NOFPS=1: a game without frame rate patches.
static int fpsPatch = 0;
unsigned sw2_mods_fps_count(void) { return getenv("NOFPS") ? 0 : 2; }
int sw2_mods_fps_rate(unsigned i) { return i ? 120 : 60; }
int sw2_mods_fps(void) { return fpsPatch; }
void sw2_mods_fps_set(int rate) { fpsPatch = rate; printf("fps patch %d\n", rate); }
bool sw2_disc_title_id(const char* path, uint32_t* id) { *id = strstr(path, "Halo") ? 0x4d530004 : 0x54430003; return true; }
unsigned nc_cheat_count(void) { return 0; }
const char* nc_cheat_name(int) { return ""; }
bool nc_cheat_on(int) { return false; }
void nc_cheat_set(int, bool) {}
void nc_dev_ohci_set_pads(unsigned) {}
void nc_log(const char* tag, const char* fmt, ...) { va_list ap; va_start(ap, fmt); printf("[%s] ", tag); vprintf(fmt, ap); putchar('\n'); va_end(ap); }
void nc_pad_rumble(unsigned, uint16_t* a, uint16_t* b) { *a = *b = 0; }
void nc_pad_set(unsigned, const NcPadState*) {}
void nc_pause_set(bool on) { printf("pause %d\n", on); }
}

int main(int argc, char** argv) {
  if (argc < 4) { fprintf(stderr, "harness <width> <height> <script>\n"); return 2; }
  setvbuf(stdout, nullptr, _IOLBF, 0);
  W = (uint32_t)atoi(argv[1]); H = (uint32_t)atoi(argv[2]);
  for (char* p = strtok(argv[3], " \n"); p; p = strtok(nullptr, " \n")) steps.push_back(p);
  makeDevice();
  if (!sw2_front_open("sdmc:/switch/sw2xbox.nro")) { fprintf(stderr, "the front end did not start\n"); return 1; }
  char path[512];
  if (sw2_front_run(path, sizeof path)) {
    printf("game %s\n", path);
    for (int i = 0; i < 150; i++) { compiled = (uint32_t)(i * 92 / 150); if (i == 75) shotWanted = "loading"; sw2_front_loading_frame(); }
    sw2_front_game_shown(); inGame = true;
    PadState pad; padInitialize(&pad, HidNpadIdType_No1);
    while (!ended && !sw2_front_quit_wanted()) {
      padUpdate(&pad); NcPadState s; sw2_front_input(&pad, &s); sw2_front_frame(); sw2_video_ui_present();
    }
    printf("ended: again %d\n", sw2_front_ended(nullptr));
  } else printf("no game\n");
  vkDeviceWaitIdle(dev);
  sw2_front_close();
  return 0;
}
