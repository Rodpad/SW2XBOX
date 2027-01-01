// SW2XBOX: the game's picture with its options (see picture_vk.h). The order: the frame through the console's
// gamma ramp, a made frame between two (framegen), SMAA or the TV signal, then the filter with the effects into
// the window, or black (BFI). What a refresh repeats is kept: only the last pass runs again.
#include "picture_vk.h"
#include "picture_spv.h"
#include "front.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <algorithm>
#include <iterator>
#include <vector>

extern "C" void nc_log(const char* tag, const char* fmt, ...);

namespace picture {

static Sw2UiHost host;
static bool attached = false, dead = false;
#define VK (*host.t)
static const unsigned SLOTS = 5;       // presents in flight
static const uint32_t NTSC_W = 768;    // the TV signal's picture: columns
static const uint32_t RAMP_BYTES = 768, RAMP_STRIDE = 1024;
static const VkFormat RGBA = VK_FORMAT_R8G8B8A8_UNORM;

/* ---------------- The choices ---------------- */
struct Code { const uint32_t* words; size_t bytes; };
#define CODE(n) Code{n, sizeof n}
static const Code FILTERS[] = {  // SW2_OPT_FILTER; 0 (off, with an effect chosen): bilinear
    CODE(PIC_F_BILINEAR), CODE(PIC_F_SHARP_BILINEAR), CODE(PIC_F_SCALE2X), CODE(PIC_F_SCALE3X), CODE(PIC_F_SCALE4X), CODE(PIC_F_CRT_GEOM),
    CODE(PIC_F_CRT_LOTTES), CODE(PIC_F_ZFAST_CRT), CODE(PIC_F_CRT_EASYMODE), CODE(PIC_F_CRT_APERTURE), CODE(PIC_F_CRT_ROYALE), CODE(PIC_F_LCD_GRID),
    CODE(PIC_F_SGSR)};  // (the last: "Upscaling: Sharp" with no filter)
static const int FILTER_COUNT = (int)std::size(FILTERS), F_SGSR = FILTER_COUNT - 1;
static const float BOOST_K[4] = {1.0f, 1.3f, 1.6f, 2.0f};                             // exponent k of 1-(1-c)^k
static const float CURVATURE[5] = {0, 0.015f, 0.03f, 0.055f, 0.09f};
static const float CORNER_RADIUS[6] = {0, 0.02f, 0.04f, 0.07f, 0.11f, 0.16f};         // of the picture's height
static const float CORNER_SOFT[4] = {0, 0.006f, 0.015f, 0.03f};
static const float VIGNETTE_STRENGTH[4] = {0, 0.3f, 0.5f, 0.75f}, VIGNETTE_START[3] = {0.75f, 0.5f, 0.2f};  // where it begins (0 centre .. 1 corner)
static const int OVERSCAN[3] = {0, 8, 16};                                            // console pixels hidden on every side
// The TV borders (Duimon's overlays, unmodified: romfs:/licenses): the picture's number and the largest 4:3
// rectangle inside its opening, in the image's 3840 x 2160.
struct Border { int file, x, y, w, h; bool flat; };
static const Border BORDERS[] = {
    {0, 0, 0, 0, 0, false}, {11, 590, 73, 2660, 1995, true}, {14, 590, 73, 2660, 1995, true}, {12, 590, 73, 2660, 1995, true}, {15, 590, 73, 2660, 1995, true},
    {3, 794, 230, 2266, 1700, false}, {13, 590, 73, 2660, 1995, true}, {19, 794, 230, 2266, 1700, false}, {16, 590, 73, 2660, 1995, true},
    {7, 711, 167, 2434, 1826, false}, {23, 711, 167, 2434, 1826, false}};
static const Border& border(int c) { return BORDERS[c > 0 && c < (int)std::size(BORDERS) ? c : 0]; }
int borderFile(int choice) { return border(choice).file; }
bool borderFlat(int choice) { return border(choice).flat; }
int borderEffect(int choice, int opt, int own) {
  const Border& b = border(choice);
  if (!b.file) return own;
  switch (opt) {
    case SW2_OPT_CURVATURE: return b.flat ? 0 : 2;
    case SW2_OPT_CORNERS: return b.flat ? 0 : b.file == 7 ? 1 : 3;
    case SW2_OPT_CORNER_SOFT: return b.file == 7 ? 1 : 2;
    case SW2_OPT_VIGNETTE: return 1;
    case SW2_OPT_VIGNETTE_SIZE: return 0;
    default: return own;
  }
}

/* ---------------- Images and passes ---------------- */
struct Image { VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; VkFormat fmt = VK_FORMAT_UNDEFINED; uint32_t w = 0, h = 0; bool laid = false; };
struct Buffer { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; uint8_t* map = nullptr; };
static uint64_t presents = 0;  // sw2_picture_record calls
struct Retired { uint64_t at; Image img; Buffer buf; };
static std::vector<Retired> retired;  // still used by a present in flight
static VkPhysicalDeviceMemoryProperties memProps;

static int memType(uint32_t bits, VkMemoryPropertyFlags want) {
  for (uint32_t i = 0; i < memProps.memoryTypeCount; i++)
    if ((bits >> i & 1) && (memProps.memoryTypes[i].propertyFlags & want) == want) return (int)i;
  return -1;
}
static void destroy(Image& t) {
  if (t.view) VK.vkDestroyImageView(host.dev, t.view, nullptr);
  if (t.img) VK.vkDestroyImage(host.dev, t.img, nullptr);
  if (t.mem) VK.vkFreeMemory(host.dev, t.mem, nullptr);
  t = Image();
}
static void destroy(Buffer& b) {
  if (b.map) VK.vkUnmapMemory(host.dev, b.mem);
  if (b.buf) VK.vkDestroyBuffer(host.dev, b.buf, nullptr);
  if (b.mem) VK.vkFreeMemory(host.dev, b.mem, nullptr);
  b = Buffer();
}
static void retire(Image& t) { if (t.img) retired.push_back({presents, t, Buffer()}); t = Image(); }
static void freeRetired(bool all) {
  size_t keep = 0;
  for (Retired& r : retired) {
    if (all || presents > r.at + SLOTS) { destroy(r.img); destroy(r.buf); }
    else retired[keep++] = r;
  }
  retired.resize(keep);
}
// t with this size and format: made when it differs. false: no memory.
static bool ensure(Image& t, uint32_t w, uint32_t h, VkFormat fmt) {
  if (t.img && t.w == w && t.h == h && t.fmt == fmt) return true;
  retire(t);
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt; ci.extent = {w, h, 1}; ci.mipLevels = ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
  ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (VK.vkCreateImage(host.dev, &ci, nullptr, &t.img) != VK_SUCCESS) { t.img = VK_NULL_HANDLE; return false; }
  VkMemoryRequirements mr;
  VK.vkGetImageMemoryRequirements(host.dev, t.img, &mr);
  int mt = memType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (mt < 0) mt = memType(mr.memoryTypeBits, 0);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = mr.size; ai.memoryTypeIndex = (uint32_t)mt;
  if (mt < 0 || VK.vkAllocateMemory(host.dev, &ai, nullptr, &t.mem) != VK_SUCCESS) { t.mem = VK_NULL_HANDLE; destroy(t); return false; }
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = t.img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt; vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (VK.vkBindImageMemory(host.dev, t.img, t.mem, 0) != VK_SUCCESS || VK.vkCreateImageView(host.dev, &vi, nullptr, &t.view) != VK_SUCCESS) { t.view = VK_NULL_HANDLE; destroy(t); return false; }
  t.w = w; t.h = h; t.fmt = fmt;
  return true;
}
static bool bufferMake(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage) {
  VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  ci.size = size; ci.usage = usage;
  if (VK.vkCreateBuffer(host.dev, &ci, nullptr, &b.buf) != VK_SUCCESS) { b.buf = VK_NULL_HANDLE; return false; }
  VkMemoryRequirements mr;
  VK.vkGetBufferMemoryRequirements(host.dev, b.buf, &mr);
  const int mt = memType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = mr.size; ai.memoryTypeIndex = (uint32_t)mt;
  if (mt < 0 || VK.vkAllocateMemory(host.dev, &ai, nullptr, &b.mem) != VK_SUCCESS) { b.mem = VK_NULL_HANDLE; destroy(b); return false; }
  void* p = nullptr;
  if (VK.vkBindBufferMemory(host.dev, b.buf, b.mem, 0) != VK_SUCCESS || VK.vkMapMemory(host.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) { destroy(b); return false; }
  b.map = (uint8_t*)p;
  return true;
}
static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da) {
  VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  b.srcStageMask = ss; b.srcAccessMask = sa; b.dstStageMask = ds; b.dstAccessMask = da; b.oldLayout = from; b.newLayout = to;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = img; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b;
  VK.vkCmdPipelineBarrier2(cb, &d);
}

static VkSampler smp = VK_NULL_HANDLE;
static VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
static VkPipelineLayout layout = VK_NULL_HANDLE;
static VkDescriptorPool pools[SLOTS];  // one a present, emptied when its slot comes round
static const uint32_t SETS = 16;       // passes in a present at most
static Buffer rampBuf;                 // a ramp for each slot
enum { P_RAMP, P_NTSC, P_LUMA, P_COARSE, P_MEDIUM, P_MOTION, P_PICK, P_MADE, P_SMAA1, P_SMAA2, P_SMAA3, P_FILTER, P_ALL = P_FILTER + FILTER_COUNT };
struct Pipe { VkPipeline p = VK_NULL_HANDLE; VkFormat fmt = VK_FORMAT_UNDEFINED; bool failed = false; };
static Pipe pipes[P_ALL];              // each made at its first use
static Image half, halfPrev, quarter, quarterPrev, coarse, medium;  // framegen: the pictures' brightness, the search's first two steps
static Image cur, prev, moves, picked, made, edges, weights, smoothed, ntsc, area, search;
static bool tablesDone = false, tablesFailed = false;

static VkPipeline pipeFor(int which, VkFormat fmt) {
  Pipe& p = pipes[which];
  if (p.p && p.fmt == fmt) return p.p;
  if (p.failed) return VK_NULL_HANDLE;
  if (p.p) { VK.vkDeviceWaitIdle(host.dev); VK.vkDestroyPipeline(host.dev, p.p, nullptr); p.p = VK_NULL_HANDLE; }  // (another window format: never seen in practice)
  static const Code FRAG[P_FILTER] = {CODE(PIC_RAMP), CODE(PIC_NTSC), CODE(PIC_LUMA), CODE(PIC_COARSE), CODE(PIC_MEDIUM), CODE(PIC_MOTION), CODE(PIC_PICK), CODE(PIC_MADE), CODE(PIC_SMAA1_FRAG), CODE(PIC_SMAA2_FRAG), CODE(PIC_SMAA3_FRAG)};
  const Code fs = which >= P_FILTER ? FILTERS[which - P_FILTER] : FRAG[which];
  const Code vs = which == P_SMAA1 ? CODE(PIC_SMAA1_VERT) : which == P_SMAA2 ? CODE(PIC_SMAA2_VERT) : which == P_SMAA3 ? CODE(PIC_SMAA3_VERT) : CODE(PIC_FULL);
  VkShaderModule m[2] = {};
  VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
  bool ok = true;
  for (int i = 0; i < 2; i++) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = (i ? fs : vs).bytes; ci.pCode = (i ? fs : vs).words;
    if (VK.vkCreateShaderModule(host.dev, &ci, nullptr, &m[i]) != VK_SUCCESS) { m[i] = VK_NULL_HANDLE; ok = false; }
    st[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT; st[i].module = m[i]; st[i].pName = "main";
  }
  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vp.viewportCount = vp.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState ba{};
  ba.colorWriteMask = 0xF;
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
  if (!ok || VK.vkCreateGraphicsPipelines(host.dev, VK_NULL_HANDLE, 1, &gi, nullptr, &p.p) != VK_SUCCESS) {
    p.p = VK_NULL_HANDLE; p.failed = true;
    nc_log("sw2xbox-ui", "picture: pipeline %d failed", which);
  }
  p.fmt = fmt;
  for (VkShaderModule s : m) if (s) VK.vkDestroyShaderModule(host.dev, s, nullptr);
  return p.p;
}

// What the passes cost on the GPU, for the log: the time at each step's end, read when the present's slot comes round.
enum { T_START, T_FRAME, T_MOTION, T_MADE, T_POST, T_WINDOW, T_ALL };
static VkQueryPool times = VK_NULL_HANDLE;
static float tickNs = 0;
static bool timed[SLOTS];
static double stepMs[T_ALL]; static int stepN = 0;
static void stamp(VkCommandBuffer cb, unsigned slot, int step) {
  if (times) VK.vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, times, slot * T_ALL + step);
}
static void timesLog() {
  if (stepN) {
    for (double& v : stepMs) v /= stepN;
    nc_log("sw2xbox-ui", "picture: GPU ms a refresh: %.2f (frame and SMAA %.2f, motion %.2f, made picture %.2f, signal or SMAA %.2f, filter %.2f; %d refreshes)",
           stepMs[1] + stepMs[2] + stepMs[3] + stepMs[4] + stepMs[5], stepMs[1], stepMs[2], stepMs[3], stepMs[4], stepMs[5], stepN);
  }
  stepN = 0;
  for (double& v : stepMs) v = 0;
}
static void timesBegin(VkCommandBuffer cb, unsigned slot) {
  if (!times) return;
  uint64_t t[T_ALL];
  if (timed[slot] && VK.vkGetQueryPoolResults(host.dev, times, slot * T_ALL, T_ALL, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
    for (int i = 1; i < T_ALL; i++) stepMs[i] += (double)(t[i] - t[i - 1]) * tickNs / 1e6;
    if (++stepN == 1200) timesLog();
  }
  VK.vkCmdResetQueryPool(cb, times, slot * T_ALL, T_ALL);
  timed[slot] = true;
  stamp(cb, slot, T_START);
}

struct Rect { int x, y, w, h; };
// One pass of `which` over r of a target already open for rendering.
static bool draw(VkCommandBuffer cb, unsigned slot, int which, VkFormat fmt, const VkImageView in[3], const void* push, uint32_t bytes, uint32_t w, uint32_t h, const Rect& r) {
  const VkPipeline p = pipeFor(which, fmt);
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = pools[slot]; ai.descriptorSetCount = 1; ai.pSetLayouts = &dsl;
  VkDescriptorSet set;
  if (!p || VK.vkAllocateDescriptorSets(host.dev, &ai, &set) != VK_SUCCESS) return false;
  VkDescriptorImageInfo ii[3];
  for (int i = 0; i < 3; i++) ii[i] = {smp, in[i] ? in[i] : in[0], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  const VkDescriptorBufferInfo bi{rampBuf.buf, slot * RAMP_STRIDE, RAMP_BYTES};
  VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
  wr[0].dstSet = wr[1].dstSet = set;
  wr[0].descriptorCount = 3; wr[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr[0].pImageInfo = ii;
  wr[1].dstBinding = 3; wr[1].descriptorCount = 1; wr[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr[1].pBufferInfo = &bi;
  VK.vkUpdateDescriptorSets(host.dev, 2, wr, 0, nullptr);
  const VkViewport vp{0, 0, (float)w, (float)h, 0, 1};
  const int x0 = std::max(0, r.x), y0 = std::max(0, r.y), x1 = std::min((int)w, r.x + r.w), y1 = std::min((int)h, r.y + r.h);
  const VkRect2D sc{{x0, y0}, {(uint32_t)std::max(0, x1 - x0), (uint32_t)std::max(0, y1 - y0)}};
  VK.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
  VK.vkCmdSetViewport(cb, 0, 1, &vp); VK.vkCmdSetScissor(cb, 0, 1, &sc);
  VK.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
  if (bytes) VK.vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, bytes, push);
  VK.vkCmdDraw(cb, 3, 1, 0, 0);
  return true;
}
static void beginRendering(VkCommandBuffer cb, VkImageView v, uint32_t w, uint32_t h, bool clear) {
  VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  a.imageView = v; a.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  a.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE; a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
  r.renderArea = {{0, 0}, {w, h}}; r.layerCount = 1; r.colorAttachmentCount = 1; r.pColorAttachments = &a;
  VK.vkCmdBeginRendering(cb, &r);
}
// One whole pass into t, left to be sampled. clear: it starts at zero.
static bool pass(VkCommandBuffer cb, unsigned slot, int which, Image& t, VkImageView a, VkImageView b, VkImageView c, const void* push, uint32_t bytes, bool clear = false) {
  if (!pipeFor(which, t.fmt)) return false;
  barrier(cb, t.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
          VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
  beginRendering(cb, t.view, t.w, t.h, clear);
  const VkImageView in[3] = {a, b, c};
  const bool ok = draw(cb, slot, which, t.fmt, in, push, bytes, t.w, t.h, {0, 0, (int)t.w, (int)t.h});
  VK.vkCmdEndRendering(cb);
  barrier(cb, t.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
          VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
  return ok;
}
// SMAA's two lookup tables, uploaded in this command buffer the first time.
static bool tables(VkCommandBuffer cb) {
  if (tablesDone || tablesFailed) return tablesDone;
  tablesFailed = true;
  struct { const char* path; Image* img; uint32_t w, h, n; VkFormat fmt; } T[2] = {
      {"romfs:/smaa/area.bin", &area, 160, 560, 2, VK_FORMAT_R8G8_UNORM}, {"romfs:/smaa/search.bin", &search, 64, 16, 1, VK_FORMAT_R8_UNORM}};
  Buffer b;
  if (!bufferMake(b, 160 * 560 * 2 + 64 * 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return false;
  VkDeviceSize at = 0;
  bool ok = true;
  for (auto& t : T) {
    const size_t bytes = (size_t)t.w * t.h * t.n;
    FILE* f = fopen(t.path, "rb");
    ok = ok && f && fread(b.map + at, 1, bytes, f) == bytes && ensure(*t.img, t.w, t.h, t.fmt);
    if (f) fclose(f);
    if (!ok) break;
    barrier(cb, t.img->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy c{};
    c.bufferOffset = at; c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; c.imageExtent = {t.w, t.h, 1};
    VK.vkCmdCopyBufferToImage(cb, b.buf, t.img->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    barrier(cb, t.img->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    at += bytes;
  }
  retired.push_back({presents, Image(), b});
  if (!ok) { nc_log("sw2xbox-ui", "picture: no SMAA (its tables)"); return false; }
  tablesFailed = false;
  return tablesDone = true;
}

bool attach(const Sw2UiHost& h) {
  if (attached) return true;
  host = h; dead = false;
  vkGetPhysicalDeviceMemoryProperties(host.phys, &memProps);
  attached = true;
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = si.minFilter = VK_FILTER_LINEAR;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  VkDescriptorSetLayoutBinding b[4] = {};
  for (uint32_t i = 0; i < 4; i++) b[i] = {i, i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  di.bindingCount = 4; di.pBindings = b;
  const VkPushConstantRange pc{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128};
  VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  li.setLayoutCount = 1; li.pSetLayouts = &dsl; li.pushConstantRangeCount = 1; li.pPushConstantRanges = &pc;
  bool ok = VK.vkCreateSampler(host.dev, &si, nullptr, &smp) == VK_SUCCESS && VK.vkCreateDescriptorSetLayout(host.dev, &di, nullptr, &dsl) == VK_SUCCESS &&
            VK.vkCreatePipelineLayout(host.dev, &li, nullptr, &layout) == VK_SUCCESS && bufferMake(rampBuf, SLOTS * RAMP_STRIDE, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
  const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SETS * 3}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SETS}};
  VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pi.maxSets = SETS; pi.poolSizeCount = 2; pi.pPoolSizes = ps;
  for (VkDescriptorPool& p : pools) ok = ok && VK.vkCreateDescriptorPool(host.dev, &pi, nullptr, &p) == VK_SUCCESS;
  VkPhysicalDeviceProperties pr;
  vkGetPhysicalDeviceProperties(host.phys, &pr);
  VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qi.queryType = VK_QUERY_TYPE_TIMESTAMP; qi.queryCount = SLOTS * T_ALL;
  tickNs = pr.limits.timestampPeriod;
  if (!pr.limits.timestampComputeAndGraphics || VK.vkCreateQueryPool(host.dev, &qi, nullptr, &times) != VK_SUCCESS) times = VK_NULL_HANDLE;
  if (!times) nc_log("sw2xbox-ui", "picture: no GPU times here");
  if (!ok) { nc_log("sw2xbox-ui", "picture: setup failed; the plain picture only"); dead = true; }
  return ok;
}
void detach() {
  if (!attached) return;
  freeRetired(true);
  for (Image* t : {&cur, &prev, &half, &halfPrev, &quarter, &quarterPrev, &coarse, &medium, &moves, &picked, &made, &edges, &weights, &smoothed, &ntsc, &area, &search}) destroy(*t);
  destroy(rampBuf);
  for (Pipe& p : pipes) { if (p.p) VK.vkDestroyPipeline(host.dev, p.p, nullptr); p = Pipe(); }
  for (VkDescriptorPool& p : pools) { if (p) VK.vkDestroyDescriptorPool(host.dev, p, nullptr); p = VK_NULL_HANDLE; }
  if (layout) VK.vkDestroyPipelineLayout(host.dev, layout, nullptr);
  if (dsl) VK.vkDestroyDescriptorSetLayout(host.dev, dsl, nullptr);
  if (smp) VK.vkDestroySampler(host.dev, smp, nullptr);
  if (times) VK.vkDestroyQueryPool(host.dev, times, nullptr);
  times = VK_NULL_HANDLE; stepN = 0;
  for (bool& b : timed) b = false;
  layout = VK_NULL_HANDLE; dsl = VK_NULL_HANDLE; smp = VK_NULL_HANDLE;
  tablesDone = tablesFailed = attached = false;
}

/* ---------------- Where the picture goes ---------------- */
struct Place { Rect to; float cx, cy, cw, ch; };  // the window's rectangle; the frame's part shown, in its pixels
static Place place(const Sw2Picture& p, float scale) {
  const float lines = p.fh / scale, cols = p.fw / scale, over = (float)OVERSCAN[std::clamp(sw2_opt_get(SW2_OPT_OVERSCAN), 0, 2)];
  const float cw = cols - 2 * over, ch = lines - 2 * over;
  float aspect = sw2_video_aspect(p.fw, p.fh);  // the whole picture's; the part shown keeps its pixels' shape
  Place o;
  o.cx = o.cy = over * scale; o.cw = cw * scale; o.ch = ch * scale;
  float x = 0, y = 0, w = (float)p.w, h = (float)p.h;
  const Border& b = border(sw2_opt_get(SW2_OPT_BORDER));
  if (b.file) {  // inside the opening, 3 of the image's pixels clear of its edge
    x = (b.x + 3) * w / 3840; y = (b.y + 3) * h / 2160;
    w = (b.w - 6) * w / 3840; h = (b.h - 6) * h / 2160;
    // A 4:3 picture fills it whatever is cropped; a wider one keeps its shape.
    if (aspect == 0 || aspect < 1.4f) { o.to = {(int)ceilf(x), (int)ceilf(y), (int)w, (int)h}; return o; }
  }
  aspect = aspect == 0 ? w / h : aspect * (cw / cols) / (ch / lines);
  float dw = w, dh = h;
  if (w / h > aspect) dw = h * aspect; else dh = w / aspect;
  if (sw2_opt_get(SW2_OPT_SCALE) == 1 && !b.file && dh >= ch) {  // whole rows for each of the console's lines
    const float k = floorf(dh / ch + 0.001f) * ch / dh;
    dh *= k; if (sw2_video_aspect(p.fw, p.fh) != 0) dw *= k;
  }
  o.to.w = (int)lroundf(dw); o.to.h = (int)lroundf(dh);
  o.to.x = (int)lroundf(x + (w - o.to.w) / 2); o.to.y = (int)lroundf(y + (h - o.to.h) / 2);
  return o;
}

/* ---------------- Frames ---------------- */
struct FilterPush { float origin[2], size[2], texSize[2], srcOff[2], src[2], corner[2], screen[2], vignette[2], curve[2], nesOff[2], nesSrc[2], frameCount, boost, upscale, pixels; };
struct NtscPush { float decode[4], inSize[2], outW, frameCount, lumaWin, chromaWin, rowsPerLine; int dotCrawl, svideo; };
struct MotionPush { int size[2], msize[2], k; float t; };
static_assert(sizeof(FilterPush) == 104 && sizeof(NtscPush) == 52 && sizeof(MotionPush) == 24, "the shaders' push constants");

// What the images hold.
static uint64_t curSerial = 0; static uint32_t curRamp = 0; static VkImageView curFrom = VK_NULL_HANDLE; static bool curOk = false, movesOk = false;
static float doneT = -1; static int donePost = -1; static uint64_t doneSerial = 0;  // smoothed / ntsc: of which frame, time and pass
static uint32_t slotRamp[SLOTS]; static bool slotRampOk[SLOTS];
// Framegen's clock, in refreshes: since the last new picture, and a picture's usual length (most of the last 8).
static int since = 0, every = 1, gaps[8], gapAt = 0;
static bool genOn = false, lit = false;

// Framegen may only use what the game leaves of the GPU. The game's pictures a second are counted without it first,
// then with it, by the clock (a GPU with too much to do drops refreshes too). Clearly fewer: it stops for a moment and
// they are counted again. More without it: it is held off for a while, longer each time. No more: the game itself
// has got slower, and framegen goes on from there.
enum Gen { GEN_MEASURE, GEN_RUN, GEN_CHECK, GEN_HELD };
static Gen genState = GEN_MEASURE;
static double winStart = 0, base = 0, slowRate = 0, heldFrom = 0, heldLen = 10, heldEnd = 0;
static int winPictures = 0, slowWindows = 0;
static uint64_t winSerial = 0;
static bool heldBack = false;
bool framegenHeld() { return heldBack; }
static double seconds() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static void genEnter(Gen g, double now) {
  // The first pictures after a change were still made before it: not counted.
  genState = g; winStart = now + (g == GEN_HELD ? 0 : 0.25); winPictures = slowWindows = 0;
}
static void govern(bool gen, uint64_t serial) {
  static const bool never = getenv("SW2XBOX_FRAMEGEN_ALWAYS") != nullptr;  // (tests: a PC's software Vulkan is always too slow)
  const double now = seconds();
  if (never && gen) { genState = GEN_RUN; return; }
  if (!gen) { genEnter(GEN_MEASURE, now); heldLen = 10; heldEnd = 0; heldBack = false; return; }
  if (genState == GEN_HELD) { if (now - heldFrom >= heldLen) { heldLen = std::min(heldLen * 2, 80.0); heldEnd = now; genEnter(GEN_MEASURE, now); } return; }
  if (now < winStart) { winSerial = serial; return; }
  if (serial != winSerial) { winSerial = serial; winPictures++; }
  const double took = now - winStart;
  if (took < (genState == GEN_RUN ? 0.5 : 0.75)) return;
  const double rate = winPictures / took;
  winStart = now; winPictures = 0;
  if (rate < 8) return;  // (a load or a still picture says nothing)
  switch (genState) {
  case GEN_MEASURE:
    nc_log("sw2xbox-ui", "framegen: %.0f pictures a second without it", rate);
    base = rate; heldBack = false; genEnter(GEN_RUN, now);
    break;
  case GEN_RUN:
    base = std::max(base, rate);
    if (heldEnd > 0 && now - heldEnd > 60) { heldLen = 10; heldEnd = 0; }  // (a minute without trouble)
    slowWindows = rate < base * 0.88 ? slowWindows + 1 : 0;
    if (slowWindows >= 2 || rate < base * 0.7) { slowRate = rate; genEnter(GEN_CHECK, now); }
    break;
  case GEN_CHECK:
    if (rate * 0.92 > slowRate) {
      nc_log("sw2xbox-ui", "framegen: held off for %.0f s (%.0f pictures a second with it, %.0f without)", heldLen, slowRate, rate);
      heldFrom = now; heldBack = true; genEnter(GEN_HELD, now);
    } else {
      nc_log("sw2xbox-ui", "framegen: goes on (%.0f pictures a second with it, %.0f without: the game itself)", slowRate, rate);
      base = std::max(rate, slowRate); genEnter(GEN_RUN, now);  // (a hitch while it was off would hide every slowdown after)
    }
    break;
  default: break;
  }
}

static unsigned madeShown = 0;

static void forget() { curOk = movesOk = genOn = false; donePost = -1; }
static void newPicture() {
  const int gap = since + 1;
  since = 0;
  if (gap > 8) return;  // (a load, a pause: says nothing about the rate)
  gaps[gapAt++ % 8] = gap;
  int count[9] = {}, best = 1;
  for (int g : gaps) if (g) count[g]++;
  for (int g = 2; g <= 8; g++) if (count[g] > count[best]) best = g;
  if (count[best] > 4 && best != every) { every = best; nc_log("sw2xbox-ui", "framegen: a picture every %d refreshes", every); }
}

static uint64_t halfSerial = 0;  // the picture half and quarter are of
// Where each 8x8 block of the picture came from in the previous one: first roughly on small copies, then closer.
static bool findMoves(VkCommandBuffer cb, unsigned slot, const Sw2Picture& p, uint64_t before, int k, uint32_t mw, uint32_t mh) {
  const int w = (int)p.fw, h = (int)p.fh, hw = (w + 2 * k - 1) / (2 * k), hh = (h + 2 * k - 1) / (2 * k), qw = (hw + 1) / 2, qh = (hh + 1) / 2;
  const int cw = ((int)mw + 1) / 2, ch = ((int)mh + 1) / 2;
  const MotionPush toHalf{{w, h}, {}, k, 0}, toQuarter{{hw, hh}, {}, 1, 1};
  const auto small = [&](Image& to2, Image& to4, VkImageView from) {
    return ensure(to2, (uint32_t)hw, (uint32_t)hh, VK_FORMAT_R8_UNORM) && ensure(to4, (uint32_t)qw, (uint32_t)qh, VK_FORMAT_R8_UNORM) &&
           pass(cb, slot, P_LUMA, to2, from, VK_NULL_HANDLE, VK_NULL_HANDLE, &toHalf, sizeof toHalf) &&
           pass(cb, slot, P_LUMA, to4, to2.view, VK_NULL_HANDLE, VK_NULL_HANDLE, &toQuarter, sizeof toQuarter);
  };
  // The last picture's copies are this one's previous ones, if it had any.
  const bool had = halfSerial == before && half.img && half.w == (uint32_t)hw && half.h == (uint32_t)hh;
  std::swap(half, halfPrev); std::swap(quarter, quarterPrev);
  halfSerial = 0;
  if ((!had && !small(halfPrev, quarterPrev, prev.view)) || !small(half, quarter, cur.view)) return false;
  halfSerial = p.serial;
  const MotionPush c{{qw, qh}, {cw, ch}, 1, 0}, d{{hw, hh}, {cw, ch}, 1, 0}, m{{w, h}, {(int)mw, (int)mh}, k, 0};
  return ensure(coarse, (uint32_t)cw, (uint32_t)ch, RGBA) && ensure(medium, mw, mh, RGBA) && ensure(moves, mw, mh, RGBA) &&
         pass(cb, slot, P_COARSE, coarse, quarter.view, quarterPrev.view, VK_NULL_HANDLE, &c, sizeof c) &&
         pass(cb, slot, P_MEDIUM, medium, half.view, halfPrev.view, coarse.view, &d, sizeof d) &&
         pass(cb, slot, P_MOTION, moves, cur.view, prev.view, medium.view, &m, sizeof m);
}

static bool record(const Sw2Picture& given) {
  const auto o = [](int id) { return sw2_opt_get(id); };
  const int bd = o(SW2_OPT_BORDER);
  const auto eff = [&](int id) { return borderEffect(bd, id, o(id)); };
  const int filter = std::clamp(o(SW2_OPT_FILTER), 0, F_SGSR - 1), aa = o(SW2_OPT_AA), sig = o(SW2_OPT_SIGNAL), boost = std::clamp(o(SW2_OPT_BOOST), 0, 3);
  const int curve = std::clamp(eff(SW2_OPT_CURVATURE), 0, 4), corners = std::clamp(eff(SW2_OPT_CORNERS), 0, 5), soft = std::clamp(eff(SW2_OPT_CORNER_SOFT), 0, 3);
  const int vig = std::clamp(eff(SW2_OPT_VIGNETTE), 0, 3), vigSize = std::clamp(eff(SW2_OPT_VIGNETTE_SIZE), 0, 2);
  bool docked = false;
  int motion = o(SW2_OPT_MOTION);
  if (motion && (!sw2_video_motion_ready(&docked) || !sw2_front_playing())) motion = MOTION_OFF;
  bool gen = motion == MOTION_FRAMEGEN || motion == MOTION_FRAMEGEN_FAST;
  static int shownMotion = 0;
  if (motion != shownMotion) { shownMotion = motion; timesLog(); nc_log("sw2xbox-ui", "motion: %s", motion == MOTION_BFI ? "BFI" : motion == MOTION_FRAMEGEN ? "framegen" : gen ? "framegen (low delay)" : "off"); }
  if (!filter && aa != AA_SMAA && !sig && !boost && !curve && !corners && !vig && !o(SW2_OPT_SCALE) && !o(SW2_OPT_OVERSCAN) && !bd && !motion) { forget(); return false; }
  // No more pixels than the window shows go through the passes: a frame drawn at 4x has 5.5 million, a 1080p window 2,
  // and SMAA alone took 5.5 ms of each. The scaling down averages what it leaves out, as the window's pass did.
  Sw2Picture p = given;
  Place at = place(given, (float)std::max(1, sw2_video_scale()));
  const float less = std::max(at.to.w / at.cw, at.to.h / at.ch);
  const bool smaller = less < 0.9f;
  if (smaller) {
    p.fw = (uint32_t)std::max(1L, lroundf(given.fw * less)); p.fh = (uint32_t)std::max(1L, lroundf(given.fh * less));
    at.cx *= less; at.cy *= less; at.cw *= less; at.ch *= less;
  }
  {  // the log says what a stretch of it ran with
    const int now[12] = {(int)p.fw, (int)p.fh, filter, aa, sig, boost, curve, corners, vig, bd, motion, (int)p.w};
    static int was[12];
    if (memcmp(now, was, sizeof now)) {
      memcpy(was, now, sizeof now);
      nc_log("sw2xbox-ui", "picture: %ux%u%s into %ux%u, filter %d, aa %d, signal %d, boost %d, curvature %d, corners %d, vignette %d, border %d, motion %d",
             given.fw, given.fh, smaller ? (" (as " + std::to_string(p.fw) + "x" + std::to_string(p.fh) + ")").c_str() : "", p.w, p.h, filter, aa, sig, boost, curve, corners, vig, bd, motion);
    }
  }
  govern(gen, p.serial);
  gen = gen && genState == GEN_RUN;
  const unsigned slot = p.slot % SLOTS;
  VkCommandBuffer cb = p.cb;
  timesBegin(cb, slot);
  VK.vkResetDescriptorPool(host.dev, pools[slot], 0);
  if (!slotRampOk[slot] || slotRamp[slot] != p.ramp_gen) { memcpy(rampBuf.map + slot * RAMP_STRIDE, p.ramp, RAMP_BYTES); slotRamp[slot] = p.ramp_gen; slotRampOk[slot] = true; }

  // The frame, through the gamma ramp.
  if (cur.w != p.fw || cur.h != p.fh) forget();
  const bool fresh = !curOk || curSerial != p.serial;
  if (!gen) { genOn = false; since = 0; movesOk = false; }
  else if (!fresh) since++;
  const float rt[4] = {1.0f / p.fw, 1.0f / p.fh, (float)p.fw, (float)p.fh};
  const auto smaa = [&](VkImageView from) {
    return tables(cb) && ensure(edges, p.fw, p.fh, VK_FORMAT_R8G8_UNORM) && ensure(weights, p.fw, p.fh, RGBA) && ensure(smoothed, p.fw, p.fh, RGBA) &&
           pass(cb, slot, P_SMAA1, edges, from, VK_NULL_HANDLE, VK_NULL_HANDLE, rt, sizeof rt, true) &&
           pass(cb, slot, P_SMAA2, weights, edges.view, area.view, search.view, rt, sizeof rt, true) &&
           pass(cb, slot, P_SMAA3, smoothed, from, weights.view, VK_NULL_HANDLE, rt, sizeof rt);
  };
  const bool early = gen && aa == AA_SMAA && !sig;  // framegen: once a picture, before the made ones, not for each refresh
  if (fresh || curRamp != p.ramp_gen || curFrom != p.frame) {
    const bool chain = gen && genOn && fresh && curOk;
    if (chain) std::swap(cur, prev);  // the last picture becomes the previous one
    const float ramp[2] = {smaller ? 1.0f / p.fw : 0, smaller ? 1.0f / p.fh : 0};
    if (!ensure(cur, p.fw, p.fh, RGBA) || !pass(cb, slot, P_RAMP, cur, p.frame, VK_NULL_HANDLE, VK_NULL_HANDLE, ramp, sizeof ramp)) { forget(); return false; }
    const uint64_t before = curSerial;
    curOk = true; curSerial = p.serial; curRamp = p.ramp_gen; curFrom = p.frame; donePost = -1;
    if (early && smaa(cur.view)) std::swap(cur, smoothed);
    stamp(cb, slot, T_FRAME);
    if (gen && fresh) {
      if (genOn) newPicture(); else since = 0;
      movesOk = false; genOn = true;
      if (chain) {
        const int k = std::max(1, (int)lroundf(p.fh / 480.0f)), mw = ((int)p.fw + 8 * k - 1) / (8 * k), mh = ((int)p.fh + 8 * k - 1) / (8 * k);
        movesOk = findMoves(cb, slot, p, before, k, (uint32_t)mw, (uint32_t)mh);
      }
    }
  } else stamp(cb, slot, T_FRAME);
  stamp(cb, slot, T_MOTION);
  // Framegen: the picture at this refresh's time. Each refresh j of a picture's n shows (j + 1) / n of the way
  // from the previous picture to it, or (low delay) the picture itself and then it moved on by j / n.
  float t = 1;
  if (gen && movesOk && since < 2 * every) {
    const int j = std::min(since, every - 1);
    t = motion == MOTION_FRAMEGEN_FAST ? 1 + (float)j / every : (float)(j + 1) / every;
  }
  VkImageView src = cur.view;
  if (fabsf(t - 1) > 0.001f) {
    const int k = std::max(1, (int)lroundf(p.fh / 480.0f));
    const uint32_t cell = 2 * (uint32_t)k;
    const MotionPush m{{(int)p.fw, (int)p.fh}, {(int)moves.w, (int)moves.h}, k, t};
    if (doneT == t && donePost >= 0 && doneSerial == p.serial && made.img) src = made.view;
    else if (ensure(picked, (p.fw + cell - 1) / cell, (p.fh + cell - 1) / cell, RGBA) && ensure(made, p.fw, p.fh, RGBA) &&
             pass(cb, slot, P_PICK, picked, cur.view, prev.view, moves.view, &m, sizeof m) &&
             pass(cb, slot, P_MADE, made, cur.view, prev.view, picked.view, &m, sizeof m)) { src = made.view; madeShown++; }
    else t = 1;
  }
  stamp(cb, slot, T_MADE);
  // The TV signal, or SMAA (a signal's blur leaves no edges to smooth).
  const float scale = (float)std::max(1, sw2_video_scale()) * (smaller ? less : 1);
  const int post = sig ? 1 + sig : aa == AA_SMAA && !early ? 1 : 0;
  const bool kept = donePost == post && doneT == t && doneSerial == p.serial;
  VkImageView tex = src;
  float texW = (float)p.fw;
  const float rgbW = (float)p.fw, texH = (float)p.fh;
  if (sig) {
    const NtscPush n{{0, 1, 0, 1}, {(float)p.fw, (float)p.fh}, (float)NTSC_W, (float)(p.serial % 65536), sig == 3 ? 6.0f : 12.0f, sig == 3 ? 18.0f : 24.0f, scale, sig == 2, sig == 3};
    if (kept || (ensure(ntsc, NTSC_W, p.fh, RGBA) && pass(cb, slot, P_NTSC, ntsc, src, VK_NULL_HANDLE, VK_NULL_HANDLE, &n, sizeof n))) { tex = ntsc.view; texW = (float)NTSC_W; }
  } else if (post == 1 && (kept || smaa(src))) tex = src = smoothed.view;
  stamp(cb, slot, T_POST);
  donePost = post; doneT = t; doneSerial = p.serial;

  // The window.
  const bool crt = filter >= 5 && filter <= 10;
  FilterPush f{};
  f.origin[0] = (float)at.to.x; f.origin[1] = (float)at.to.y; f.size[0] = (float)at.to.w; f.size[1] = (float)at.to.h;
  const float kx = texW / rgbW;
  f.texSize[0] = texW; f.texSize[1] = texH; f.srcOff[0] = at.cx * kx; f.srcOff[1] = at.cy; f.src[0] = at.cw * kx; f.src[1] = at.ch;
  f.nesOff[0] = at.cx; f.nesOff[1] = at.cy; f.nesSrc[0] = at.cw; f.nesSrc[1] = at.ch;
  f.corner[0] = at.to.h * CORNER_RADIUS[corners]; f.corner[1] = std::max(1.0f, at.to.h * CORNER_SOFT[soft]);
  f.screen[0] = (float)p.w; f.screen[1] = (float)p.h;
  f.vignette[0] = VIGNETTE_STRENGTH[vig]; f.vignette[1] = VIGNETTE_START[vigSize];
  f.curve[0] = CURVATURE[curve] * 0.75f; f.curve[1] = CURVATURE[curve];  // per axis: wider than tall, as a 4:3 tube
  f.frameCount = (float)(p.serial % 65536); f.boost = BOOST_K[boost]; f.pixels = scale;
  const bool pairs = crt && sw2_opt_get(SW2_OPT_SCANLINES) == 0 && p.fh / scale >= 400 && p.fh / scale < 700;
  f.upscale = pairs ? scale * 2 : scale;
  barrier(cb, p.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
          VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
  beginRendering(cb, p.view, p.w, p.h, true);
  // BFI: every other refresh is black. In handheld one more is, every 10 seconds, which swaps the two: on an LCD the
  // same refresh always lit can leave a faint image behind for a while.
  static int bfi = 0;
  bfi = motion == MOTION_BFI ? bfi + 1 : 0;
  if (motion != MOTION_BFI || p.strobe) lit = true;  // (strobe: the presenter puts them in)
  else if (docked || bfi < 1200) lit = !lit;
  else if (!lit) bfi = 0;
  else lit = false;
  bool ok = true;
  if (lit) {
    const VkImageView in[3] = {tex, src, VK_NULL_HANDLE};
    const int with = !filter && sw2_opt_get(SW2_OPT_UPSCALE) && at.to.h > at.ch ? F_SGSR : filter;
    ok = draw(cb, slot, P_FILTER + with, p.format, in, &f, sizeof f, p.w, p.h, at.to) || draw(cb, slot, P_FILTER, p.format, in, &f, sizeof f, p.w, p.h, at.to);
  }
  VK.vkCmdEndRendering(cb);
  stamp(cb, slot, T_WINDOW);
  if (!ok) { dead = true; nc_log("sw2xbox-ui", "picture: drawing failed; the plain picture only"); }
  return ok;
}
}  // namespace picture

extern "C" unsigned sw2_picture_made(void) { return picture::madeShown; }
extern "C" bool sw2_picture_record(const Sw2Picture* p) {
  if (!picture::attached || picture::dead || !p->fw || !p->fh) return false;
  picture::presents++;
  picture::freeRetired(false);
  return picture::record(*p);
}
