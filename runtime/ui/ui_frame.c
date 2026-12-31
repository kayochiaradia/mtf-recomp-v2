// The settings menu's frame (see ui_frame.h). doc: docs/dev/reference/ui.md#the-frame
#include "ui_frame.h"

#include <math.h>
#include <string.h>

#include "ui_strings.h"
#include "ui_theme.h"

UiSize ui_frame_size(const UiList *l) {
    float fit = fminf((float)l->w / UI_VW, (float)l->h / UI_VH), z = fit > 0 ? l->scale / fit : 1.0f;
    return z < 0.92f ? UI_SIZE_SMALL : z > 1.12f ? UI_SIZE_LARGE : UI_SIZE_MEDIUM;
}

float ui_frame_margin(const UiList *l) {
    return roundf((float)l->h * (ui_frame_size(l) == UI_SIZE_LARGE ? 0.05f : 0.025f)) / l->scale;
}

float ui_frame_banner(const UiList *l) {
    return roundf(fmaxf(UI_BANNER_MIN, ui_frame_margin(l) + UI_BANNER_OVER) * l->scale) / l->scale;
}

void ui_frame(const UiList *l, float bar, UiFrame *f) {
    UiRect s = f->screen = ui_screen(l);
    f->margin = ui_frame_margin(l);
    f->banner = (UiRect){s.x, s.y, s.w, ui_frame_banner(l)};
    f->bar = (UiRect){s.x, s.y + s.h - UI_BAR_HEIGHT * bar, s.w, UI_BAR_HEIGHT};
    float w = fminf(fmaxf(s.w * 0.4f, UI_CARD_MIN), s.w * 0.6f), top = s.y + f->banner.h + UI_EDGE;
    f->card = (UiRect){s.x + UI_EDGE, top, w, f->bar.y - UI_EDGE - top};
    f->rows = (UiRect){f->card.x + UI_CARD_PAD_X, f->card.y + UI_CARD_PAD_Y, w - 2 * UI_CARD_PAD_X,
                       f->card.h - 2 * UI_CARD_PAD_Y};
    float x = f->card.x + w + UI_HELP_GAP, room = s.x + s.w - UI_EDGE - x;
    f->help = (UiRect){x, top, fminf(room, UI_HELP_MAX), f->card.h};
}

float ui_frame_text(void) {
    static const char *const LONG[] = {"de", "es-ES", "es-419", "fr", "it", "nl", "pl", "pt-BR", "ru"};
    const char *code = ui_strings_code();
    for (unsigned i = 0; i < sizeof LONG / sizeof *LONG; i++)
        if (!strcmp(code, LONG[i])) return 0.9f;
    return 1.0f;
}
