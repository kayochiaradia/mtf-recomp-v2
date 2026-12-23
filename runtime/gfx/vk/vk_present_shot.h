// Screenshots of what is shown: which frames, the copy to the CPU and the PNG.
// doc: docs/dev/reference/vk-present.md#screenshots
#pragma once
#include "vk_int.h"

typedef struct {
    uint32_t w, h;
    VkFormat fmt;
    uint64_t frame;
    unsigned made;              // 0: the game's picture; k: the k-th frame generation made before it (-g<k> in the name)
    const char *dir, *prefix;
} VkShot;

int vk_shot_copy(VkCommandBuffer cb, VkImage img, uint32_t w, uint32_t h, VkBuf *b);   // 0: no host memory, said
int vk_shot_write(VkBuf *b, const VkShot *s);   // after the copy completed; frees b; 1 when the file was written
