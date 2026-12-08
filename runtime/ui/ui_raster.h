// The CPU's drawing of an overlay list: what the Vulkan overlay does, pixel for pixel within rounding (pixel centres
// at +0.5, the top-left fill rule, colours and texture coordinates interpolated across each triangle, bilinear
// sampling clamped to the edge, src * a + dst * (1 - a)). For the golden-image self-test and the docs' pictures of the
// menu, which therefore hold no game picture. doc: docs/dev/reference/ui.md#the-cpu-rasteriser
#pragma once
#include <stdint.h>

#include "backend/gfx_overlay.h"

// Draws list over rgb: w x h pixels of 3 bytes, rows `stride` bytes apart. The list's textures must hold every
// pixel (the atlas and image sheet themselves, not a copy of some bands).
void ui_raster(const OvList *list, uint8_t *rgb, uint32_t w, uint32_t h, uint64_t stride);
