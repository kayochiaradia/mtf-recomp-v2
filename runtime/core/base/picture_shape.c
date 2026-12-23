// doc: docs/dev/reference/vi.md#wide-pictures
#include "picture_shape.h"

#include <string.h>

// Shapes are pairs, width and height. The monitors sold as 21:9 are 43:18 (3440x1440) or 64:27 (2560x1080): "21x9" is
// the first, the most common one; "auto" follows the monitor's own.
typedef struct { uint32_t w, h; } Shape;
static const Shape GAME = {16, 9}, ULTRAWIDE = {43, 18}, SUPER_ULTRAWIDE = {32, 9};
static uint64_t g_monitor;   // atomic; width << 32 | height, 0: not known
static uint64_t g_wide;      // atomic; the same of the game's picture, 0: not wider than 16:9

static int wider(Shape a, Shape b) { return (uint64_t)a.w * b.h > (uint64_t)b.w * a.h; }

void picture_shape_monitor(int width, int height) {
    uint64_t v = width > 0 && height > 0 ? (uint64_t)width << 32 | (uint32_t)height : 0;
    __atomic_store_n(&g_monitor, v, __ATOMIC_RELEASE);
}

// Never narrower than the game's own shape (its cameras frame the court for 16:9), nor wider than 32:9.
static Shape monitor_shape(void) {
    uint64_t v = __atomic_load_n(&g_monitor, __ATOMIC_ACQUIRE);
    Shape s = {(uint32_t)(v >> 32), (uint32_t)v};
    if (!v || !wider(s, GAME)) return GAME;
    return wider(s, SUPER_ULTRAWIDE) ? SUPER_ULTRAWIDE : s;
}

uint32_t picture_shape_width(const char *value, uint32_t lines) {
    Shape s = !strcmp(value, "21x9") ? ULTRAWIDE : !strcmp(value, "32x9") ? SUPER_ULTRAWIDE
              : !strcmp(value, "auto") ? monitor_shape() : GAME;
    if (s.w == GAME.w && s.h == GAME.h) return lines * 16 / 9;
    return (uint32_t)((uint64_t)lines * s.w / s.h + 4) & ~7u;
}

void picture_shape_output(uint32_t width, uint32_t height) {
    int wide = (uint64_t)width * 9 > (uint64_t)height * 16 + 16;   // 16:9 rounded to whole pixels is not wide
    __atomic_store_n(&g_wide, wide ? (uint64_t)width << 32 | height : 0, __ATOMIC_RELEASE);
}

int picture_shape_wide(uint32_t *width, uint32_t *height) {
    uint64_t v = __atomic_load_n(&g_wide, __ATOMIC_ACQUIRE);
    *width = (uint32_t)(v >> 32), *height = (uint32_t)v;
    return v != 0;
}

static __thread int t_banner;
void picture_shape_set_banner(int on) { t_banner = on; }
int picture_shape_banner(void) { return t_banner; }
