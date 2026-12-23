// The shape of the game's picture (the aspect-ratio setting): how wide it is for a number of lines.
// doc: docs/dev/reference/vi.md#wide-pictures
#pragma once
#include <stdint.h>

void picture_shape_monitor(int width, int height);   // the monitor the game opens on: the shape of "auto"
// The width of a picture of this many lines in a value of aspect-ratio, a multiple of 8; 16:9 exactly for "game".
uint32_t picture_shape_width(const char *value, uint32_t lines);

void picture_shape_output(uint32_t width, uint32_t height);   // the size the game draws at
int picture_shape_wide(uint32_t *width, uint32_t *height);    // 1 and that size when it is wider than 16:9, else 0

// This thread is drawing a banner: a layer of the 2D that crosses the whole picture, its words kept in the middle 16:9.
void picture_shape_set_banner(int on);
int picture_shape_banner(void);
