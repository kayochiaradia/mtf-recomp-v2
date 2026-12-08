// The menu's pictures: the image sheet the overlay samples for OV_TEX_IMAGE, holding the project's logo (the owner's
// drawing, tools/brand/make_icon.py; nothing of Nintendo's). doc: docs/dev/reference/ui.md#logo-and-icon
#pragma once
#include <stdint.h>

#include "ui_draw.h"

// The sheet (made on first use); NULL when out of memory.
const OvTexture *ui_image_sheet(void);
// 1 when this build has the logo (tools/brand ran when it was built).
int ui_logo_present(void);
// Draws the logo into r (virtual units). Nothing when the build has none.
void ui_logo(UiList *l, UiRect r);
// The logo's straight RGBA pixels and size (the window icon on Linux); NULL when the build has none.
const uint8_t *ui_logo_pixels(int *size);
