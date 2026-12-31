// The controller applet's screen (see ui_applet.h), with the console's controller selection layout. doc:
// docs/dev/reference/ui.md#the-controller-applet
#include "ui_applet.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "base/version.h"
#include "ui_image.h"
#include "ui_strings.h"
#include "ui_text.h"
#include "ui_theme.h"
#include "ui_view.h"

#define CARD_GAP 24.0f
#define CARD_W_MAX 366.0f
#define CARD_BAR 6.0f
#define PANEL UI_HEX(0xf1f1f1, 255)
#define BAND UI_HEX(0x323232, 255)
#define INK UI_HEX(0x37383c, 255)
#define MUTED UI_HEX(0x656870, 255)
#define BLUE UI_HEX(0x3568ad, 255)
#define WHITE UI_HEX(0xf4f6f8, 255)
#define SIDE 72.0f           // the support screen's side padding

static UiStyle style(float size, UiWeight w, uint32_t rgba) {
    return (UiStyle){size, w, 0, 0, rgba, UI_FONT_MENU};
}

// What the game asked for, in words.
static void request_text(const ControllerAppletView *v, char *out, size_t cap) {
    char a[16], b[16];
    snprintf(a, sizeof a, "%d", v->min), snprintf(b, sizeof b, "%d", v->max);
    if (v->single) snprintf(out, cap, "%s", ui_str("ui.applet.players.single"));
    else if (v->min == v->max) ui_strf(out, cap, "ui.applet.players.exact", "n", b, NULL);
    else if (v->min <= 1) ui_strf(out, cap, "ui.applet.players.upto", "max", b, NULL);
    else ui_strf(out, cap, "ui.applet.players.range", "min", a, "max", b, NULL);
}

static void centred(UiList *l, float cx, float cy, const char *text, float size, uint32_t color) {
    UiStyle st = style(size, UI_REGULAR, color);
    ui_text(l, cx - ui_text_width(l, text, &st) * 0.5f, ui_baseline_centred(cy, &st), text, &st);
}

// Original line drawings in virtual pixels, used in the layout guide and the connected slots.
static void pad_symbol(UiList *l, float cx, float cy, uint32_t color) {
    float edge[] = {cx-50,cy+22, cx-43,cy-16, cx-34,cy-24, cx-18,cy-24, cx-13,cy-20,
                    cx+13,cy-20, cx+18,cy-24, cx+34,cy-24, cx+43,cy-16, cx+50,cy+22,
                    cx+47,cy+28, cx+40,cy+28, cx+26,cy+12, cx-26,cy+12,
                    cx-40,cy+28, cx-47,cy+28, cx-50,cy+22};
    ui_polyline(l, edge, sizeof edge / (2 * sizeof *edge), 3, color);
    ui_circle(l, cx-28, cy-8, 6, color);
    ui_rect(l, (UiRect){cx-19, cy+1, 13, 3}, color);
    ui_rect(l, (UiRect){cx-14, cy-4, 3, 13}, color);
    ui_circle(l, cx+26, cy-12, 3, color);
    ui_circle(l, cx+18, cy-5, 3, color);
    ui_circle(l, cx+34, cy-5, 3, color);
    ui_circle(l, cx+26, cy+2, 3, color);
}

static void pair_symbol(UiList *l, float cx, float cy, uint32_t ink, uint32_t fill) {
    for (int side = 0; side < 2; side++) {
        float x = cx + (side ? 5 : -30);
        ui_round_rect(l, (UiRect){x, cy-36, 25, 72}, 12, ink);
        ui_round_rect(l, (UiRect){x+3, cy-33, 19, 66}, 9, fill);
        ui_circle(l, x+12, cy+(side ? 11 : -11), 6, ink);
        ui_circle(l, x+12, cy+(side ? -13 : 13), 3, ink);
    }
}

static void card(UiList *l, const ControllerAppletView *v, int i, UiRect r) {
    int on = (v->present >> i) & 1;
    float cx = r.x + r.w * 0.5f;
    ui_round_rect(l, r, 18, on ? BLUE : UI_HEX(0xa9aaad, 255));
    float edge = on ? 3 : 2;
    ui_round_rect(l, (UiRect){r.x + edge, r.y + edge, r.w - edge * 2, r.h - edge * 2}, 17,
                  on ? UI_HEX(0xffffff, 255) : PANEL);
    if (v->has_colors)
        ui_rect(l, (UiRect){r.x + 18, r.y, r.w - 36, CARD_BAR}, v->colors[i] | 0xff000000u);
    char num[8];
    snprintf(num, sizeof num, "%d", i + 1);
    int explain = v->has_explain && v->explain[i][0];
    centred(l, cx, r.y + r.h * (on ? 0.16f : explain ? 0.36f : 0.50f), num, on ? 32 : 52, on ? INK : MUTED);
    if (on) {
        const char *name = v->family[i] ? v->family[i] : ui_str("ui.applet.connected");
        if (!strcmp(name, "Keyboard"))
            ui_icon(l, cx, r.y + r.h * 0.38f, 0, NULL, 0, "A", 54, BLUE);
        else if (strstr(name, "Joy-Con"))
            pair_symbol(l, cx, r.y + r.h * 0.38f, BLUE, UI_HEX(0xffffff, 255));
        else
            pad_symbol(l, cx, r.y + r.h * 0.38f, BLUE);
        UiStyle st = style(23, UI_SEMIBOLD, INK);
        if (ui_text_width(l, name, &st) < r.w - 24)
            centred(l, cx, r.y + r.h * 0.57f, name, 23, INK);
        else
            ui_text_wrap(l, r.x + 12, r.y + r.h * 0.51f, r.w - 24, 27, 2, name, &st, 1);
    }
    if (explain) {
        UiStyle st = style(19, UI_REGULAR, MUTED);
        ui_clip(l, r);
        ui_text_wrap(l, r.x + 16, r.y + r.h * 0.69f, r.w - 32, 24, 4, v->explain[i], &st, 1);
        ui_clip_none(l);
    }
}

// A button prompt: the button's icon (the keyboard's key cap for the keyboard family) and its label.
static void prompt(UiList *l, float x, float cy, int b, const char *label, const UiAppletPrompts *p, uint32_t rgba) {
    const char *key = b ? p->key_b : p->key_a;
    int kb = p->family && !strcmp(p->family, "keyboard") && key;
    float w = kb ? ui_icon(l, x + 14, cy, 0, NULL, 0, key, 32, rgba)
                 : ui_icon(l, x + 14, cy, b ? 0xE0E1 : 0xE0E0, p->family, p->position, NULL, 32, rgba);
    UiStyle st = style(UI_HINT_SIZE, UI_REGULAR, rgba);
    ui_text(l, x + (w > 28 ? w : 28) + 8, ui_baseline_centred(cy, &st), label, &st);
}

UiRect ui_applet_card(UiRect s, int max, int i) {
    float n = (float)(max > 0 ? max : 1), avail = s.w - 2 * SIDE;
    float w = (avail - (n - 1) * CARD_GAP) / n;
    if (w > CARD_W_MAX) w = CARD_W_MAX;
    float x = s.x + (s.w - (n * w + (n - 1) * CARD_GAP)) * 0.5f;
    return (UiRect){x + (float)i * (w + CARD_GAP), s.y + s.h * 0.397f, w, s.h * 0.34f};
}

// The Change Grip/Order screen's bands, numbered slots and confirmation prompt. The PC input layer also
// accepts keyboards and single-button joins, so the instructions describe that actual input.
static void support(UiList *l, UiRect s, const ControllerAppletView *v, const UiAppletPrompts *p) {
    float cx = s.x + s.w * 0.5f;
    ui_rect(l, s, BAND);
    ui_rect(l, (UiRect){s.x, s.y + s.h * 0.225f, s.w, s.h * 0.67f}, PANEL);
    char request[160];
    request_text(v, request, sizeof request);
    float mid = s.y + s.h * 0.112f;
    pair_symbol(l, cx - 310, mid, WHITE, BAND);
    pad_symbol(l, cx + 310, mid, WHITE);
    centred(l, cx, mid, request, 27, WHITE);
    const char *join = ui_str(v->take_over ? "ui.applet.empty" : "ui.applet.rejoin");
    UiStyle body = style(30, UI_REGULAR, INK);
    if (ui_text_width(l, join, &body) > s.w - 2 * SIDE)
        ui_text_wrap(l, s.x + SIDE, s.y + s.h * 0.26f, s.w - 2 * SIDE, 35, 2, join, &body, 1);
    else
        centred(l, cx, s.y + s.h * 0.31f, join, 30, INK);
    for (int i = 0; i < v->max; i++) card(l, v, i, ui_applet_card(s, v->max, i));

    float cy = s.y + s.h * 0.819f;
    UiStyle st = style(32, UI_REGULAR, v->can_confirm ? INK : MUTED);
    const char *done = ui_str("ui.applet.done");
    float x = cx - (ui_text_width(l, done, &st) + 64) * 0.5f;
    const char *key = p->family && !strcmp(p->family, "keyboard") ? p->key_a : NULL;
    ui_icon(l, x + 22, cy, 0xE0E0, p->family, p->position, key, 44, v->can_confirm ? BLUE : MUTED);
    ui_text(l, x + 64, ui_baseline_centred(cy, &st), done, &st);
}

// The dark screens (the strap guide, an error's code, a notice): the menu's banner and hint bar, and a card with the
// title and the text.
static void dark(UiList *l, const char *title, const char *text, const UiAppletPrompts *p) {
    UiFrame f;
    ui_frame(l, 1, &f);
    ui_rect(l, f.screen, UI_C_BACKDROP);
    ui_view_banner(l, &f, 1);
    float w = fminf(960, f.screen.w - 2 * UI_EDGE), in = w - 2 * (UI_CARD_PAD_X + UI_ROWS_IN);
    UiStyle head = style(UI_HELP_SIZE, UI_BOLD, UI_C_ACCENT), body = style(24, UI_REGULAR, UI_C_INK);
    head.tracking = UI_SEC_TRACK;
    float line = body.size * UI_LINE, h = line * (float)ui_text_wrap(l, 0, 0, in, line, 0, text, &body, 0);
    UiRect c = {f.screen.x + (f.screen.w - w) * 0.5f, 0, w, h + UI_SEC_H + 2 * UI_EDGE};
    c.y = (f.banner.y + f.banner.h + f.bar.y - c.h) * 0.5f;
    ui_shadow(l, c, UI_R_CARD, 6, 24, UI_C_SHADOW);
    ui_round_rect(l, c, UI_R_CARD, UI_C_SUNKEN);
    float x = c.x + UI_CARD_PAD_X + UI_ROWS_IN;
    ui_text_fit(l, x, ui_baseline_centred(c.y + UI_EDGE + UI_SEC_H * 0.5f - 6, &head), in, title, &head, UI_LEFT);
    ui_text_wrap(l, x, c.y + UI_EDGE + UI_SEC_H, in, line, 0, text, &body, 1);
    prompt(l, f.bar.x + UI_EDGE, f.bar.y + f.bar.h * 0.5f, 0, ui_str("ui.applet.close"), p, UI_C_SAND);
}

void ui_applet_draw(UiList *l, const ControllerAppletView *v, const UiAppletPrompts *p) {
    UiRect s = ui_screen(l);
    char text[1400];
    if (v->screen == APPLET_ERROR_VIEW) {
        snprintf(text, sizeof text, "%04u-%04u", 2000 + (v->error_code & 511), (v->error_code >> 9) & 8191);
        dark(l, ui_str("ui.applet.error"), text, p);
    } else if (v->screen == APPLET_NOTICE_VIEW) {
        ui_strf(text, sizeof text, v->body_key, "path", v->path, "version", rt_version(), NULL);
        dark(l, ui_str(v->title_key), text, p);
    } else if (v->screen == CONTROLLER_APPLET_STRAP_GUIDE) {
        dark(l, ui_str("ui.applet.strap.title"), ui_str("ui.applet.strap.body"), p);
    } else {
        support(l, s, v, p);
        prompt(l, s.x + s.w - SIDE - 190, s.y + s.h - 60, 1, ui_str("ui.applet.cancel"), p, WHITE);
    }
    ui_clip_none(l);
}
