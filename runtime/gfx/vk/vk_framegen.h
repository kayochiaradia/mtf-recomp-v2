// Pictures made between the game's last two, by optical flow on the GPU. One object, owned by the present thread.
// doc: docs/dev/reference/vk-framegen.md#what-it-is
#pragma once
#include "vk_fg_fit.h"
#include "vk_fg_pace.h"
#include "vk_int.h"

typedef struct { VkImage img; VkFormat fmt; uint32_t w, h; } VkFgPicture;   // in VK_IMAGE_LAYOUT_GENERAL

// Records the taking of the game's picture and, when the one before it was taken too, factor - 1 pictures between them.
// Returns how many it recorded (0: this picture only starts a pair, or the GPU lacks something: said once). The
// caller submits and waits for the commands before it asks for the pictures.
unsigned vk_framegen_record(VkCommandBuffer cb, const VkFgPicture *game, unsigned factor);
int vk_framegen_cut(void);                   // after the wait: the two pictures are not one motion; show the game's alone
VkFgPicture vk_framegen_made(unsigned k);    // k = 0.. in the order they are shown
int vk_framegen_unable(void);                // the GPU lacks something or memory: none will be made
void vk_framegen_reset(void);                // the next picture starts a new pair (frames missing, a replay, off)
void vk_framegen_stop(void);                 // nothing of it is in flight
void vk_framegen_stats_log(void);
