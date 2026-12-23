// Large depth targets made ahead of their first pass (vk_target_ahead.c).
// doc: docs/dev/reference/vk-formats.md#large-depth-targets
#pragma once
#include "vk_int.h"

void vk_target_ahead_start(void);
void vk_target_ahead_stop(void);      // no thread and no image left; before the device goes
void vk_target_ahead_note(const NvnTexView *v, int stored);   // a guest thread described v; stored: it has an image
// The image of ci, bound, if one was made ahead (waits for the one being made); 0: make it here. Replay thread.
int vk_target_ahead_take(const VkImageCreateInfo *ci, VkImage *image, VkAlloc *memory);
void vk_target_ahead_present(void);   // a present recorded: images nobody took are given back

// This run's counts: described, made, taken, waited for, begun too late, given back unused, no room in GPU memory.
typedef struct { uint64_t noted, made, taken, waits, late, expired, refused, held, peak; } VkTargetAhead;
void vk_target_ahead_counts(VkTargetAhead *out);
void vk_target_ahead_test(int hold, uint64_t cap, uint32_t age);   // self-tests: hold the helper; 0: the defaults
int vk_target_ahead_idle(uint64_t timeout_ns);                     // self-tests: nothing waits or is being made
