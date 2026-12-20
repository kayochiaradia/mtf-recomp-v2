// The viewports of a draw as the device can take them, and the clip-space correction that keeps a too large one's
// picture. doc: docs/dev/reference/vk-caps.md#viewport-limits
//
// NVN allows viewports past a Vulkan device's maxViewportDimensions and viewportBoundsRange: the game's shadow
// cascades zoom a small part of the sun's view with one (15,582 x 20,353 every frame of the tutorial, over the 16,384
// of many devices; 54,391 x 61,604 at a court's first frame, over the RTX 5080's 32,768). The idea is the old
// project's (MarioTennisFeverRecomp 206495b, MIT: THIRD_PARTY_NOTICES.md): on an axis past the limits the host
// viewport is the render target's own extent, and the program that fans each caster out by its viewport mask moves
// every vertex so its window position is the one the game's viewport gives:
//   x' = x * k.x + w * k.z,   y' = y * k.y + w * k.w
//   k = {gw / hw, gh / hh, (2 (gx - hx) + gw - hw) / hw, (2 (gy - hy) + gh - hh) / hh}
// (g the game's viewport, h the host's; heights keep their sign, so the upper-left flip is already in them). The
// program that fans out by its viewport mask has the coefficients through a binding of its own (`viewport_fix`,
// sm86-interface.md#the-format); any other program's last stage before the rasteriser gets viewport 0's as a pushed
// constant, in a pipeline variant made for such draws only (vk_spirv_position.c). With the correction off
// (--vk-viewport-fix 0) or a variant that cannot be made, the viewport is kept inside the limits (its projection
// changes; logged and counted).
#include <string.h>

#include "vk_exec.h"

int vk_viewport_fits(const VkViewport *v, const VkVpLimits *l) {
    float y0 = v->height < 0 ? v->y + v->height : v->y, h = v->height < 0 ? -v->height : v->height;
    return v->width <= l->max_w && h <= l->max_h && v->x >= l->lo && v->x + v->width <= l->hi && y0 >= l->lo &&
           y0 + h <= l->hi;
}

// The viewport already fits. Limit just the translation, including the far end of a flipped viewport.
// doc: docs/dev/reference/vk-caps.md#viewport-limits
void vk_viewport_jitter(VkViewport *v, const float offset[2], const float bounds[2]) {
    float x = v->x + offset[0], y = v->y + offset[1];
    float right = bounds[1] - v->width;
    float lo = v->height < 0 ? bounds[0] - v->height : bounds[0];
    float hi = v->height < 0 ? bounds[1] : bounds[1] - v->height;
    v->x = x < bounds[0] ? bounds[0] : x > right ? right : x;
    v->y = y < lo ? lo : y > hi ? hi : y;
}

int vk_viewport_clamp(VkViewport *v, const VkVpLimits *l) {
    VkViewport o = *v;
    float y0 = v->height < 0 ? v->y + v->height : v->y, h = v->height < 0 ? -v->height : v->height;   // rows y0..y0+h
    if (v->x < l->lo) v->width -= l->lo - v->x, v->x = l->lo;
    if (v->width > l->max_w) v->width = l->max_w;
    if (v->x + v->width > l->hi) v->width = l->hi - v->x;
    if (y0 < l->lo) h -= l->lo - y0, y0 = l->lo;
    if (h > l->max_h) h = l->max_h;
    if (y0 + h > l->hi) h = l->hi - y0;
    if (v->height < 0) v->y = y0 + h, v->height = -h;
    else v->y = y0, v->height = h;
    return memcmp(&o, v, sizeof o) != 0;
}

int vk_viewport_correct(VkViewport *v, float k[4], const VkVpLimits *l, float target_w, float target_h) {
    k[0] = k[1] = 1, k[2] = k[3] = 0;
    if (vk_viewport_fits(v, l)) return 0;
    VkViewport g = *v;
    float y0 = g.height < 0 ? g.y + g.height : g.y, h = g.height < 0 ? -g.height : g.height;
    if (g.width > l->max_w || g.x < l->lo || g.x + g.width > l->hi) v->x = 0, v->width = target_w;
    if (h > l->max_h || y0 < l->lo || y0 + h > l->hi) {
        if (g.height < 0) v->y = target_h, v->height = -target_h;
        else v->y = 0, v->height = target_h;
    }
    k[0] = g.width / v->width, k[1] = g.height / v->height;
    k[2] = (2 * (g.x - v->x) + g.width - v->width) / v->width;
    k[3] = (2 * (g.y - v->y) + g.height - v->height) / v->height;
    return 1;
}
