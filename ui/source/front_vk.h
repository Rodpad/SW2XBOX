/* The front end's Vulkan side, between the presenter (video/source/video.c) and gfx (uigfx_vk.h). */
#ifndef SW2_FRONT_VK_H
#define SW2_FRONT_VK_H

#include <stdbool.h>
#include <volk.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    VkPhysicalDevice phys;
    VkDevice dev;
    const struct VolkDeviceTable *t;    /* the device's functions (kept while the front end is on) */
    bool anisotropy;                    /* samplerAnisotropy is enabled on the device */
} Sw2UiHost;
/* Given by video.c: the device; false: none. */
bool sw2_video_ui_host(Sw2UiHost *host);

/* front.cpp: draws the last built frame over the image being presented (COLOR_ATTACHMENT_OPTIMAL before and
 * after, no rendering open). */
void sw2_front_record(VkCommandBuffer cb, VkImage image, VkImageView view, VkFormat format, uint32_t w, uint32_t h);

/* picture_vk.cpp: the game's frame drawn into the image being presented (as above, but its old contents don't
 * matter), with the picture options (front.h). false: none is chosen and nothing was recorded; the presenter
 * draws the frame itself. */
typedef struct {
    VkCommandBuffer cb;
    VkImage image;
    VkImageView view;
    VkFormat format;
    uint32_t w, h;
    VkImageView frame;              /* the game's frame, in SHADER_READ_ONLY_OPTIMAL */
    uint32_t fw, fh;
    uint64_t serial;                /* a new value with each new frame */
    const uint8_t (*ramp)[256];     /* the display's gamma ramp: red, green, blue */
    uint32_t ramp_gen;
    unsigned slot;                  /* which of the presents in flight (0-4) this is */
    bool strobe;                /* the presenter puts black frame insertion's black refreshes in */
} Sw2Picture;
bool sw2_picture_record(const Sw2Picture *p);
/* framegen: the pictures made and shown so far */
unsigned sw2_picture_made(void);

#ifdef __cplusplus
}
#endif
#endif
