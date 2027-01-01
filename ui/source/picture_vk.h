// SW2XBOX: the game's picture with the options SW2PS2 has (anti-aliasing, TV signal, CRT and other filters,
// brightness, curvature, corners, vignette, overscan, TV borders, black frame insertion, frame generation),
// drawn with Vulkan in the presenter's command buffer in place of its own plain pass. With none of them chosen
// it draws nothing and the presenter shows the frame as ever.
#pragma once
#include "front_vk.h"

namespace picture {
bool attach(const Sw2UiHost& host);
void detach();  // the GPU idle
// The options' choices (front.h's SW2_OPT_*, in the order of the menus' names).
enum { AA_OFF, AA_FXAA, AA_SMAA };
enum { MOTION_OFF, MOTION_BFI, MOTION_FRAMEGEN, MOTION_FRAMEGEN_FAST };
bool framegenHeld();         // framegen is on, and off for now: the GPU had no time for it
int borderFile(int choice);  // the number of a TV border's picture (romfs:/tv-borders/NN.png); 0: none
bool borderFlat(int choice);
// What a TV border sets by itself (the shape of its tube): the choice of a curvature, corner... option under it.
int borderEffect(int choice, int opt, int own);
}
