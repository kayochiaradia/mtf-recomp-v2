// The game's 2D in a picture wider than 16:9: what the generated code asks at the sites of recomp/versions.py
// LAYER_SHAPE_SITES, HUD_WIDTH_SITES and PANE_SCALE_SITES. doc: docs/dev/reference/vi.md#wide-pictures
#include <string.h>

#include "overrides.h"
#include "base/picture_shape.h"

// Kinds of layer. A banner (the racket's name in a match's introduction) crosses the picture from edge to edge, so it
// stays wide. So does 0x107: the pictures on the stadium's screens, which go black when they are made 16:9.
// The menus, the pause and the messages are in one layer, and split screen draws both players' scores in another; the
// kinds the game fits itself belong to one player's view. Two more kinds lie over everything, whole pictures of 16:9
// like the menus': the notice about the controllers (layout/nxt/rm_on_popup) and the ball that bounces in a corner while
// something loads (ral_loading).
enum { KIND_BANNER = 0x2D, KIND_MENUS = 0x101, KIND_SPLIT_HUD = 0x102, KIND_NOTICE = 0x10B, KIND_LOADING = 0x10C };
enum { FOUR_VIEWS = 4 };   // the game draws a fitted layer another way then: left alone

static __thread int t_whole;   // the layer being drawn is fitted in the whole picture, not in a player's view

uint32_t layer_shape(uint32_t kind, uint32_t fitted, uint32_t views) {
    uint32_t w, h;
    picture_shape_set_banner(kind == KIND_BANNER);
    t_whole = !fitted && views != FOUR_VIEWS && picture_shape_wide(&w, &h) &&
              (kind == KIND_MENUS || kind == KIND_SPLIT_HUD || kind == KIND_NOTICE || kind == KIND_LOADING);
    return fitted || t_whole;
}

uint32_t layer_rect_bits(uint32_t value, uint32_t field) {
    uint32_t w, h;
    if (!t_whole || !picture_shape_wide(&w, &h)) return value;
    if (field == LAYER_X) return 0;   // 0 as a float and as an integer
    float f = (float)w;
    if (field == LAYER_WIDTH_FLOAT) memcpy(&w, &f, 4);
    return w;
}

uint32_t layer_side(uint32_t side) { return t_whole ? 0 : side; }

void layer_done(void) {
    t_whole = 0;
    picture_shape_set_banner(0);
}

uint32_t hud_width(uint32_t width) {
    uint32_t w, h;
    return picture_shape_wide(&w, &h) && width == w ? h * 16 / 9 : width;
}

uint32_t pane_scale_bits(uint32_t value, uint32_t width, uint32_t height) {
    uint32_t wide, high;
    if (!picture_shape_wide(&wide, &high)) return value;
    float v, w, h;
    memcpy(&v, &value, 4), memcpy(&w, &width, 4), memcpy(&h, &height, 4);
    if (w != (float)wide || h != (float)high) return value;   // drawn into a texture of its own
    v *= h * (16.0f / 9) / w;
    memcpy(&value, &v, 4);
    return value;
}
