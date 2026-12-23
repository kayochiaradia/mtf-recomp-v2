// The wait for the graphics made ahead of the game, with its progress on the window (prepare.c).
// doc: docs/dev/reference/vk-pipelines.md#the-progress-bar
#pragma once
#include "vk/vk_backend.h"

// Waits until the device's list is ready. result: the counts, for the installer's child (which also gets progress
// lines); NULL at the game's own start. 0: the player closed the window.
int prepare_graphics(VkPreparation *result);
// 0-99: how far the work is. By the time each part takes at a start, or by its count while Setup makes everything.
unsigned prepare_percent(const VkPreparation *p, int setup);
// The bar's next position on its way from `shown` to `target`, dt_ns later: it never goes back nor past the target.
float prepare_glide(float shown, unsigned target, uint64_t dt_ns);
