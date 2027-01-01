// SW2XBOX: SW2UI's drawing (sw2ui/source/uigfx.h, the interface part) with Vulkan, recorded into the
// game presenter's own command buffer, so the menus sit over the running game on one swapchain.
// Every call is made on the presenter's thread.
#pragma once
#include <volk.h>
#include <string>
#include "uigfx.h"

namespace gfx {

struct VkHost {
  VkPhysicalDevice phys;
  VkDevice dev;
  const VolkDeviceTable* t;  // the device's functions (kept: must outlive this)
  bool anisotropy;           // samplerAnisotropy is enabled on the device
};
bool vkAttach(const VkHost& host, std::string& error);
void vkDetach();  // the GPU must be idle
bool vkAttached();

// The window's size from here on, before beginFrame (the interface is laid out on UI_W x UI_H and drawn
// at the window's own resolution: sharp in 4K). canCopy: the swapchain's images can be copied from
// (else no blur, kept screens or screenshots).
void vkTarget(uint32_t w, uint32_t h, bool canCopy);

// The image being presented: in COLOR_ATTACHMENT_OPTIMAL before and after, no rendering open.
struct VkFrame {
  VkCommandBuffer cb;
  VkImage image;
  VkImageView view;
  VkFormat format;
  uint32_t w, h;
};
const int VK_FRAMES = 5;  // the presenter's frames in flight: what a frame used is freed that many frames later
void vkRecord(const VkFrame& f);  // draws the last beginFrame..endFrame, once

bool vkFramePending();    // a finished frame not drawn yet
uint64_t vkFrameHash();   // of the last finished frame's content (0: nothing drawn): the same picture, the same hash
bool vkAnimating(bool withUploads = true);       // textures still to upload, or a screenshot on its way: present even an unchanged picture

}  // namespace gfx
