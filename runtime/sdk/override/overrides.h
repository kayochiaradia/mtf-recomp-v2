// The SDK functions this runtime replaces by name (core/loader/override.h), outside the NVN front end.
// doc: docs/dev/reference/loader.md#sdk-overrides
#pragma once
#include <stdint.h>

#include "loader/override.h"

extern const OvrEntry ov_nv_entries[], ov_vi_entries[], ov_font_entries[], ov_streamplay_entries[];
extern const int ov_nv_count, ov_vi_count, ov_font_count, ov_streamplay_count;

// Adds every table here to the registry (before the boot).
void sdk_overrides_register(void);
void ov_hid_trace_register(void);
void ov_resolution_layer(const Cpu *c);
uint32_t ov_resolution_query(const Cpu *c, uint32_t tier);

// The font engine whose state is at `state` forgets the glyph it kept for a button icon (ov_font.c).
void font_forget_icon(uint64_t state, uint32_t character);

// The 2D of a picture wider than 16:9 (ov_shape.c); called by the generated code.
// 1: this kind of layer is drawn in the middle 16:9 (fitted: the game's own answer; views: how many it draws)
uint32_t layer_shape(uint32_t kind, uint32_t fitted, uint32_t views);
// A field of the view that layer is fitted in: the whole picture for a layer both players share.
enum { LAYER_X, LAYER_WIDTH_FLOAT, LAYER_WIDTH_INT };
uint32_t layer_rect_bits(uint32_t value, uint32_t field);
uint32_t layer_side(uint32_t side);   // the view that layer belongs to: 1 left, 2 right, 0 neither
void layer_done(void);                                              // that layer is drawn
uint32_t hud_width(uint32_t width);                                 // the width a position of the match's 2D is worked out from
uint32_t pane_scale_bits(uint32_t value, uint32_t width, uint32_t height);   // a 3D pane's offset or width, as float bits

// nv::InitializeGraphics was called: the block it gave (ov_nv.c).
int ov_nv_booted(uint64_t *mem, uint64_t *size);
