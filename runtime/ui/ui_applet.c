// The controller applet's screen (see ui_applet.h), in the menu's look (ui_theme.h). doc:
// docs/dev/reference/ui.md#the-controller-applet
#include "ui_applet.h"

#include <stdio.h>
#include <string.h>

#include "ui_image.h"
#include "ui_strings.h"
#include "ui_text.h"
#include "ui_theme.h"

#define CARD_GAP 24.0f
#define CARD_W_MAX 300.0f
#define CARD_H 380.0f
#define CARD_TOP 300.0f      // below the header and the request line
#define CARD_BAR 6.0f
#define NUMBER_SIZE 72.0f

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
static void header(UiList *l, UiRect s, const char *title, const char *request) {
    float x = s.x + UI_PAD_X, top = s.y + UI_HEAD_TOP;
    if (ui_logo_present()) {
        ui_logo(l, (UiRect){x, top + 2.5f, UI_LOGO, UI_LOGO});
        x += UI_LOGO + UI_LOGO_GAP;
    }
    UiStyle sm = style(UI_SMALL_SIZE, UI_BOLD, UI_SMALL_TRACK, 1, UI_C_DIM);
    ui_text(l, x, ui_baseline_centred(top + 7.5f, &sm), "MTF Recomp · v2", &sm);
    UiStyle h1 = style(UI_H1_SIZE, UI_EXTRABOLD, UI_H1_TRACK, 1, UI_C_TEXT);
    ui_text(l, x, ui_baseline_centred(top + 34.0f, &h1), title, &h1);
    if (!request) return;
    UiStyle h2 = style(UI_H2_SIZE, UI_EXTRABOLD, UI_H2_TRACK, 1, UI_C_FLAME2);
    float y = top + 130.0f;
    ui_text(l, s.x + (s.w - ui_text_width(l, request, &h2)) * 0.5f, ui_baseline_centred(y, &h2), request, &h2);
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

// Player i's card: its colour (the game's, else the theme's), the number, the controller on it or how to join, and
// the game's text for it.
static void card(UiList *l, const ControllerAppletView *v, int i, UiRect r) {
    int on = (v->present >> i) & 1;
    ui_round_rect(l, r, 14, on ? UI_RGBA(255, 255, 255, 20) : UI_RGBA(255, 255, 255, 8));
    uint32_t bar = v->has_colors ? (v->colors[i] | 0xff000000u) : on ? UI_C_BALL : UI_C_PIP_OFF;
    if (on) ui_glow(l, (UiRect){r.x, r.y, r.w, CARD_BAR}, 18, ui_alpha(bar, 0.5f));
    ui_rect(l, (UiRect){r.x + 14, r.y, r.w - 28, CARD_BAR}, bar);
    char label[64], num[8];
    snprintf(num, sizeof num, "%d", i + 1);
    ui_strf(label, sizeof label, "ui.applet.player", "n", num, NULL);
    UiStyle lab = style(UI_SEC_SIZE, UI_BOLD, UI_SEC_TRACK, 1, on ? UI_C_DIM : UI_C_FAINT);
    float cx = r.x + r.w * 0.5f;
    ui_text(l, cx - ui_text_width(l, label, &lab) * 0.5f, ui_baseline_centred(r.y + 44, &lab), label, &lab);
    UiStyle big = style(NUMBER_SIZE, UI_EXTRABOLD, 0, 0, on ? UI_C_TEXT : UI_C_FAINT);
    ui_text(l, cx - ui_text_width(l, num, &big) * 0.5f, ui_baseline_centred(r.y + 116, &big), num, &big);
    const char *who = on ? (v->family[i] ? v->family[i] : ui_str("ui.applet.connected")) : ui_str("ui.applet.empty");
    UiStyle st = style(UI_ROW_SIZE, on ? UI_SEMIBOLD : UI_REGULAR, 0, 0, on ? UI_C_TEXT : UI_C_DIM);
    int lines = ui_text_wrap(l, 0, 0, r.w - 40, UI_P_LINE, 2, who, &st, 0);
    float wy = r.y + 190 - (float)(lines - 1) * UI_P_LINE * 0.5f;
    if (lines == 1) ui_text(l, cx - ui_text_width(l, who, &st) * 0.5f, ui_baseline_centred(wy, &st), who, &st);
    else ui_text_wrap(l, r.x + 20, wy - UI_P_LINE * 0.5f, r.w - 40, UI_P_LINE, 2, who, &st, 1);
    if (v->has_explain && v->explain[i][0]) {
        UiStyle p = style(UI_P_SIZE, UI_REGULAR, 0, 0, UI_C_PARA);
        ui_rect(l, (UiRect){r.x + 20, r.y + 240, r.w - 40, 1}, UI_C_LINE);
        ui_text_wrap(l, r.x + 20, r.y + 256, r.w - 40, UI_P_LINE, 4, v->explain[i], &p, 1);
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
    if (v->screen == CONTROLLER_APPLET_STRAP_GUIDE) {
        prompt(l, x0, cy, 0, ui_str("ui.applet.close"), p, 0);
        return;
    }
    float x = prompt(l, x0, cy, 0, ui_str("ui.applet.done"), p, !v->can_confirm);
    prompt(l, x, cy, 1, ui_str("ui.applet.cancel"), p, 0);
    char text[160], n[16];
    snprintf(n, sizeof n, "%d", v->min > 0 ? v->min : 1);
    if (v->can_confirm) snprintf(text, sizeof text, "%s", ui_str("ui.applet.ready"));
    else if (v->min <= 1) snprintf(text, sizeof text, "%s", ui_str("ui.applet.need.one"));
    else ui_strf(text, sizeof text, "ui.applet.need", "min", n, NULL);
    UiStyle st = style(UI_FOOT_SIZE, UI_BOLD, UI_FOOT_TRACK, 1, v->can_confirm ? UI_C_BALL : UI_C_AMBER);
    float w = ui_text_width(l, text, &st);
    ui_text(l, x1 - w, ui_baseline_centred(cy, &st), text, &st);
    ui_circle(l, x1 - w - 16, cy, 3, v->can_confirm ? UI_C_BALL : UI_C_AMBER);
}

UiRect ui_applet_card(UiRect s, int max, int i) {
    float n = (float)(max > 0 ? max : 1), avail = s.w - 2 * UI_PAD_X;
    float w = (avail - (n - 1) * CARD_GAP) / n;
    if (w > CARD_W_MAX) w = CARD_W_MAX;
    float x = s.x + (s.w - (n * w + (n - 1) * CARD_GAP)) * 0.5f;
    return (UiRect){x + (float)i * (w + CARD_GAP), s.y + CARD_TOP, w, CARD_H};
}

static void support(UiList *l, UiRect s, const ControllerAppletView *v) {
    for (int i = 0; i < v->max; i++) card(l, v, i, ui_applet_card(s, v->max, i));
    if (!v->take_over) {   // the applet disconnected every controller: each joins again at a press
        UiStyle p = style(UI_P_SIZE, UI_REGULAR, 0, 0, UI_C_PARA);
        const char *t = ui_str("ui.applet.rejoin");
        float y = s.y + CARD_TOP + CARD_H + 48;
        ui_text(l, s.x + (s.w - ui_text_width(l, t, &p)) * 0.5f, ui_baseline_centred(y, &p), t, &p);
    }
}

static void strap_guide(UiList *l, UiRect s) {
    float w = 900, x = s.x + (s.w - w) * 0.5f, y = s.y + CARD_TOP;
    UiStyle p = style(UI_ROW_SIZE + 2, UI_REGULAR, 0, 0, UI_C_PARA);
    ui_rect(l, (UiRect){x, y - 24, w, 1}, UI_C_LINE);
    ui_text_wrap(l, x, y, w, 30, 0, ui_str("ui.applet.strap.body"), &p, 1);
}

void ui_applet_draw(UiList *l, const ControllerAppletView *v, const UiAppletPrompts *p) {
    UiRect s = ui_screen(l);
    backdrop(l, s);
    if (v->screen == CONTROLLER_APPLET_STRAP_GUIDE) {
        header(l, s, ui_str("ui.applet.strap.title"), NULL);
        strap_guide(l, s);
    } else {
        char request[160];
        request_text(v, request, sizeof request);
        header(l, s, ui_str("ui.applet.title"), request);
        support(l, s, v);
    }
    footer(l, s, v, p);
    ui_clip_none(l);
}
