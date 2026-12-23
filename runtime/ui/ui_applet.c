// The controller applet's screen (see ui_applet.h), with the console's controller selection layout. doc:
// docs/dev/reference/ui.md#the-controller-applet
#include "ui_applet.h"

#include <stdio.h>
#include <string.h>

#include "ui_image.h"
#include "ui_strings.h"
#include "ui_text.h"
#include "ui_theme.h"

#define CARD_GAP 24.0f
#define CARD_W_MAX 366.0f
#define CARD_TOP 300.0f      // below the header and the request line
#define CARD_BAR 6.0f
#define PANEL UI_HEX(0xf1f1f1, 255)
#define BAND UI_HEX(0x323232, 255)
#define INK UI_HEX(0x37383c, 255)
#define MUTED UI_HEX(0x656870, 255)
#define BLUE UI_HEX(0x3568ad, 255)

static UiStyle style(float size, UiWeight w, float track, int upper, uint32_t rgba) {
    return (UiStyle){size, w, track, upper, rgba};
}

// The whole window, opaque: the console's applet hides the game.
static void backdrop(UiList *l, UiRect s) {
    ui_rect(l, s, UI_RGBA(9, 10, 13, 255));
    float cx = s.x + s.w * 0.5f, cy = s.y + s.h * 0.4f, rx = s.w * 1.2f, ry = s.h * 0.9f;
    ui_ellipse_ring(l, cx, cy, rx * 0.55f, ry * 0.55f, rx, ry, UI_C_VIGNETTE & 0xffffffu, UI_C_VIGNETTE);
}

// The logo, "MTF RECOMP · V2" and the title; the request under it.
static void strap_header(UiList *l, UiRect s, const char *title) {
    float x = s.x + UI_PAD_X, top = s.y + UI_HEAD_TOP;
    if (ui_logo_present()) {
        ui_logo(l, (UiRect){x, top + 2.5f, UI_LOGO, UI_LOGO});
        x += UI_LOGO + UI_LOGO_GAP;
    }
    UiStyle sm = style(UI_SMALL_SIZE, UI_BOLD, UI_SMALL_TRACK, 1, UI_C_DIM);
    ui_text(l, x, ui_baseline_centred(top + 7.5f, &sm), "MTF Recomp · v2", &sm);
    UiStyle h1 = style(UI_H1_SIZE, UI_EXTRABOLD, UI_H1_TRACK, 1, UI_C_TEXT);
    ui_text(l, x, ui_baseline_centred(top + 34.0f, &h1), title, &h1);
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
    UiStyle st = style(size, UI_REGULAR, 0, 0, color);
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
        UiStyle st = style(23, UI_SEMIBOLD, 0, 0, INK);
        if (ui_text_width(l, name, &st) < r.w - 24)
            centred(l, cx, r.y + r.h * 0.57f, name, 23, INK);
        else
            ui_text_wrap(l, r.x + 12, r.y + r.h * 0.51f, r.w - 24, 27, 2, name, &st, 1);
    }
    if (explain) {
        UiStyle st = style(19, UI_REGULAR, 0, 0, MUTED);
        ui_clip(l, r);
        ui_text_wrap(l, r.x + 16, r.y + r.h * 0.69f, r.w - 32, 24, 4, v->explain[i], &st, 1);
        ui_clip_none(l);
    }
}

// A button prompt: the button's icon (the keyboard's key cap for the keyboard family) and its label.
static float prompt(UiList *l, float x, float cy, int b, const char *label, const UiAppletPrompts *p, int dim) {
    uint32_t key_bg = dim ? ui_alpha(UI_C_KEY_BG, 0.3f) : UI_C_KEY_BG;
    const char *key = b ? p->key_b : p->key_a;
    int kb = p->family && !strcmp(p->family, "keyboard") && key;
    float w = kb ? ui_icon(l, x + 14, cy, 0, NULL, 0, key, 30, key_bg)
                 : ui_icon(l, x + UI_KEY * 0.5f, cy, b ? 0xE0E1 : 0xE0E0, p->family, p->position, NULL, 30, key_bg);
    if (w <= 0) w = UI_KEY;
    x += (kb ? w : UI_KEY) + UI_KEY_GAP;
    UiStyle st = style(UI_FOOT_SIZE, UI_BOLD, UI_FOOT_TRACK, 1, dim ? UI_C_FAINT : UI_C_DIM);
    return x + ui_text(l, x, ui_baseline_centred(cy, &st), label, &st) + UI_FOOT_GAP;
}

// The footer: the prompts at the left, what is still needed (or that all is ready) at the right.
static void footer(UiList *l, UiRect s, const ControllerAppletView *v, const UiAppletPrompts *p) {
    float x0 = s.x + UI_PAD_X, x1 = s.x + s.w - UI_PAD_X;
    float foot_y = s.y + s.h - UI_FOOT_BOTTOM - UI_KEY - UI_FOOT_TOP, cy = foot_y + UI_FOOT_TOP + UI_KEY * 0.5f;
    ui_rect(l, (UiRect){x0, foot_y, x1 - x0, 1}, UI_C_LINE);
    if (v->screen != CONTROLLER_APPLET_SUPPORT) {
        prompt(l, x0, cy, 0, ui_str("ui.applet.close"), p, 0);
        return;
    }
    prompt(l, x1 - 190, cy, 1, ui_str("ui.applet.cancel"), p, 0);
}

UiRect ui_applet_card(UiRect s, int max, int i) {
    float n = (float)(max > 0 ? max : 1), avail = s.w - 2 * UI_PAD_X;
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
    pair_symbol(l, cx - 310, mid, UI_C_TEXT, BAND);
    pad_symbol(l, cx + 310, mid, UI_C_TEXT);
    centred(l, cx, mid, request, 27, UI_C_TEXT);
    const char *join = ui_str(v->take_over ? "ui.applet.empty" : "ui.applet.rejoin");
    UiStyle body = style(30, UI_REGULAR, 0, 0, INK);
    if (ui_text_width(l, join, &body) > s.w - 2 * UI_PAD_X)
        ui_text_wrap(l, s.x + UI_PAD_X, s.y + s.h * 0.26f, s.w - 2 * UI_PAD_X, 35, 2, join, &body, 1);
    else
        centred(l, cx, s.y + s.h * 0.31f, join, 30, INK);
    for (int i = 0; i < v->max; i++) card(l, v, i, ui_applet_card(s, v->max, i));

    float cy = s.y + s.h * 0.819f;
    UiStyle st = style(32, UI_REGULAR, 0, 0, v->can_confirm ? INK : MUTED);
    const char *done = ui_str("ui.applet.done");
    float x = cx - (ui_text_width(l, done, &st) + 64) * 0.5f;
    const char *key = p->family && !strcmp(p->family, "keyboard") ? p->key_a : NULL;
    ui_icon(l, x + 22, cy, 0xE0E0, p->family, p->position, key, 44, v->can_confirm ? BLUE : MUTED);
    ui_text(l, x + 64, ui_baseline_centred(cy, &st), done, &st);
}

static void strap_guide(UiList *l, UiRect s) {
    float w = 900, x = s.x + (s.w - w) * 0.5f, y = s.y + CARD_TOP;
    UiStyle p = style(UI_ROW_SIZE + 2, UI_REGULAR, 0, 0, UI_C_PARA);
    ui_rect(l, (UiRect){x, y - 24, w, 1}, UI_C_LINE);
    ui_text_wrap(l, x, y, w, 30, 0, ui_str("ui.applet.strap.body"), &p, 1);
}

void ui_applet_draw(UiList *l, const ControllerAppletView *v, const UiAppletPrompts *p) {
    UiRect s = ui_screen(l);
    if (v->screen == APPLET_ERROR_VIEW) {
        backdrop(l, s);
        strap_header(l, s, ui_str("ui.applet.error"));
        char code[32];
        snprintf(code, sizeof code, "%04u-%04u", 2000 + (v->error_code & 511), (v->error_code >> 9) & 8191);
        centred(l, s.x + s.w * 0.5f, s.y + s.h * 0.5f, code, 52, UI_C_TEXT);
    } else if (v->screen == CONTROLLER_APPLET_STRAP_GUIDE) {
        backdrop(l, s);
        strap_header(l, s, ui_str("ui.applet.strap.title"));
        strap_guide(l, s);
    } else {
        support(l, s, v, p);
    }
    footer(l, s, v, p);
    ui_clip_none(l);
}
