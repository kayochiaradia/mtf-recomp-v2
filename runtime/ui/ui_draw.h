// The draw list the menu is made of: solid and gradient rectangles, lines, soft-edged convex shapes (rounded
// rectangles, circles, glows), glyph and image quads, clip rectangles. Callers draw in virtual units, a 1920 x 1080
// screen; the list holds window pixels: the virtual screen scaled to fit the window and centred, the way the game's
// picture is. doc: docs/dev/reference/ui.md#the-draw-list
#pragma once
#include <stdint.h>

#include "backend/gfx_overlay.h"

#define UI_VW 1920.0f
#define UI_VH 1080.0f
// The glyph atlas (ui_font.c) is UI_ATLAS x UI_ATLAS; its top-left 4 x 4 pixels are full coverage, which solid shapes
// sample (UI_WHITE_UV).
#define UI_ATLAS 2048
#define UI_WHITE_UV (2.0f / UI_ATLAS)

// A colour: the bytes R, G, B, A in memory order (OvVertex.rgba), sRGB-encoded.
#define UI_RGBA(r, g, b, a) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | (uint32_t)(a) << 24)
#define UI_HEX(h, a) UI_RGBA(((h) >> 16) & 0xff, ((h) >> 8) & 0xff, (h) & 0xff, (a))
uint32_t ui_alpha(uint32_t rgba, float k);   // the colour with its alpha multiplied by k
uint32_t ui_mix(uint32_t a, uint32_t b, float t);   // a at 0, b at 1 (every channel)

typedef struct {
    float x, y, w, h;
} UiRect;

typedef struct {
    OvVertex *v;
    uint32_t *idx;
    OvCmd *cmd;
    uint32_t nv, ni, ncmd, cap_v, cap_i, cap_c;
    uint32_t w, h;            // the window, pixels
    float scale, ox, oy;      // pixel = o + virtual * scale
    int32_t clip[4];          // the current clip rectangle, pixels
    uint32_t tex;             // the current texture (OvTex)
    uint64_t allocs;          // growths of the arrays (a steady menu makes none)
    const OvTexture *texture[OV_TEXTURES];
} UiList;

// Starts a list for a window of w x h pixels (cleared; the arrays kept). The virtual screen's scale is min(w/1920,
// h/1080) times `zoom` (the menu size option: 1 medium), centred.
void ui_list_begin(UiList *l, uint32_t w, uint32_t h, float zoom);
// The finished list, as the overlay takes it (pointers into l: valid until l changes).
OvList ui_list_view(const UiList *l);
void ui_list_free(UiList *l);

// Virtual units to pixels and back.
float ui_px(const UiList *l, float v);   // a length
float ui_to_px_x(const UiList *l, float x);
float ui_to_px_y(const UiList *l, float y);
float ui_from_px_x(const UiList *l, float px);
float ui_from_px_y(const UiList *l, float py);
// The whole window in virtual units (wider or taller than 1920 x 1080 when the window's shape differs).
UiRect ui_screen(const UiList *l);

// The clip rectangle (virtual units, intersected with the window); ui_clip_none: the whole window.
void ui_clip(UiList *l, UiRect r);
void ui_clip_none(UiList *l);

// Rectangles, their edges snapped to whole pixels (a thin one is at least one pixel high or wide).
void ui_rect(UiList *l, UiRect r, uint32_t rgba);
void ui_rect_hgrad(UiList *l, UiRect r, uint32_t left, uint32_t right);
void ui_rect_vgrad(UiList *l, UiRect r, uint32_t top, uint32_t bottom);
// A soft-edged convex polygon (virtual units, in order); its edge fades to nothing over `fringe` pixels (1: smooth
// edges; more: a glow). The polygon is the solid part.
void ui_convex(UiList *l, const float *xy, int n, uint32_t rgba, float fringe);
void ui_round_rect(UiList *l, UiRect r, float radius, uint32_t rgba);
// The same with a radius per corner: top-left, top-right, bottom-right, bottom-left (0: a square corner).
void ui_round_rect4(UiList *l, UiRect r, const float radius[4], uint32_t rgba);
// The outline of a rounded rectangle, `width` virtual units wide, inside r (CSS's border), one pixel wide at least.
void ui_round_border(UiList *l, UiRect r, float radius, float width, uint32_t rgba);
// The shadow a card r casts outside itself (CSS's box-shadow 0 dy blur): nothing is drawn under the card, which may
// be see-through.
void ui_shadow(UiList *l, UiRect r, float radius, float dy, float blur, uint32_t rgba);
// A line through n points (virtual units, in order), `width` pixels wide with a one-pixel soft edge each side (anti-
// aliased); its joins mitred, a sharp one cut short. Narrower than a pixel: one pixel at that share of the colour.
void ui_polyline(UiList *l, const float *xy, int n, float width, uint32_t rgba);
// The area between a line through n points (virtual units, x rising) and the level `base` under it: a vertical
// gradient from `top` at the highest point to `bottom` at the base (the colours of its corners, interpolated).
void ui_area(UiList *l, const float *xy, int n, float base, uint32_t top, uint32_t bottom);
void ui_circle(UiList *l, float cx, float cy, float radius, uint32_t rgba);
// A glow around r: `rgba` at the rectangle, nothing `spread` virtual units out.
void ui_glow(UiList *l, UiRect r, float spread, uint32_t rgba);
// The ring between two ellipses centred on (cx, cy): `inner` colour on the inner one (radii rx0, ry0), `outer` on the
// outer one (rx1, ry1): a radial gradient (the vignette).
void ui_ellipse_ring(UiList *l, float cx, float cy, float rx0, float ry0, float rx1, float ry1, uint32_t inner,
                     uint32_t outer);
// A textured quad in pixels: (x0, y0)-(x1, y1) showing texture coordinates (u0, v0)-(u1, v1) of `tex`.
void ui_quad_px(UiList *l, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                uint32_t rgba, uint32_t tex);

// The texture each OvTex index is (set by the font atlas and the image sheet).
void ui_list_textures(UiList *l, const OvTexture *atlas, const OvTexture *image);
