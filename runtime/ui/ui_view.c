// The settings menu drawn (see ui_view.h): the banner with the tabs, the card, the hint bar, and the startup progress
// view. The rows, the help card and the questions have files of their own (ui_view_parts.h).
// doc: docs/dev/reference/ui.md#the-view
#include "ui_view.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui_image.h"
#include "ui_strings.h"
#include "ui_theme.h"
#include "ui_view_parts.h"

// ---- what the drawing files share
UiStyle ui_v_style(float size, UiWeight w, uint32_t rgba) {
    return (UiStyle){size, w, 0, 0, rgba, UI_FONT_MENU};
}

static UiRect meet(UiRect a, UiRect b) {
    float x0 = fmaxf(a.x, b.x), y0 = fmaxf(a.y, b.y);
    float x1 = fminf(a.x + a.w, b.x + b.w), y1 = fminf(a.y + a.h, b.y + b.h);
    return (UiRect){x0, y0, fmaxf(x1 - x0, 0), fmaxf(y1 - y0, 0)};
}

void ui_v_hit(UiView *v, UiRect r, UiHitKind k, int arg) {
    UiMenu *m = v->m;
    r = meet(r, v->view);
    if (r.w > 0 && r.h > 0 && m->nhits < (int)(sizeof m->hits / sizeof m->hits[0]))
        m->hits[m->nhits++] = (UiHit){r.x, r.y, r.w, r.h, (uint8_t)k, (int16_t)arg};
}

int ui_v_over(const UiView *v, UiRect r) {
    r = meet(r, v->view);
    return v->o->pointer && v->o->mx >= r.x && v->o->mx < r.x + r.w && v->o->my >= r.y && v->o->my < r.y + r.h;
}

void ui_v_outline(UiView *v, UiRect r, int focus) {
    if (v->o->pointer) {
        if (ui_v_over(v, r)) ui_round_border(v->l, r, UI_R_ROW, 2, ui_alpha(UI_C_FOCUS, 0.45f));
    } else if (focus) {
        ui_round_rect(v->l, r, UI_R_ROW, UI_C_HOVER);
        ui_round_border(v->l, r, UI_R_ROW, 2, UI_C_FOCUS);
    }
}

void ui_v_arrow(UiList *l, float cx, float cy, float size, float turn, uint32_t rgba) {
    float a = turn * 1.5707963f, c = cosf(a), s = sinf(a), u = size * 0.25f;
    const float at[6] = {-u, -u * 0.5f, 0, u * 0.5f, u, -u * 0.5f};   // pointing down
    float p[6];
    for (int i = 0; i < 6; i += 2) p[i] = cx + at[i] * c - at[i + 1] * s, p[i + 1] = cy + at[i] * s + at[i + 1] * c;
    ui_polyline(l, p, 3, size * 0.1f * l->scale, rgba);
}

void ui_v_check(UiList *l, float cx, float cy, float size, uint32_t rgba) {
    const float p[6] = {cx - size * 0.3f, cy, cx - size * 0.08f, cy + size * 0.22f, cx + size * 0.32f, cy - size * 0.22f};
    ui_polyline(l, p, 3, size * 0.13f * l->scale, rgba);
}

// ---- the startup progress view: opaque, the game has not supplied a picture yet. Returns the space left between
// the label and the value for the fit test.
float ui_view_preparing(UiList *l, float percent) {
    if (percent > 100) percent = 100;
    ui_rect(l, ui_screen(l), UI_C_BACKDROP);
    ui_logo(l, (UiRect){888, 315, 144, 144});
    UiStyle name = {UI_NAME_SIZE, UI_REGULAR, UI_NAME_TRACK, 0, UI_C_INK, UI_FONT_DISPLAY};
    ui_text_fit(l, 600, 510, 720, "MTF Recomp", &name, UI_CENTRE);
    UiStyle heading = ui_v_style(32, UI_REGULAR, UI_C_INK), value = ui_v_style(32, UI_BOLD, UI_C_ACCENT);
    char number[12];
    snprintf(number, sizeof number, "%u%%", (unsigned)percent);
    float right = 1320 - ui_text_width(l, number, &value);
    float left = 600 + ui_text(l, 600, 632, ui_str("ui.preparing"), &heading);
    ui_text(l, right, 632, number, &value);
    ui_round_rect(l, (UiRect){600, 666, 720, 12}, 6, UI_C_BORDER);
    float filled = 720.0f * percent / 100;
    if (filled > 0) ui_round_rect(l, (UiRect){600, 666, filled, 12}, 6, UI_C_ACCENT);
    ui_circle(l, 600 + filled, 672, 13, UI_C_ACCENT);
    return right - left;
}

static int keyboard(const UiView *v) { return !v->o->family || !strcmp(v->o->family, "keyboard"); }

// ---- the banner: the ribbon, the logo and the name at the left, the tabs in the middle, the version at the right
typedef struct {
    float x, w[UI_MAX_TABS], size, pad;
} Tabs;

// The tabs between `left` and `right`: centred in the window when they fit there, their padding and then their texts
// smaller when they do not. Returns the room left over (below 0: the texts had to shrink).
static float place_tabs(const UiView *v, float left, float right, Tabs *t) {
    const UiMenu *m = v->m;
    const CfgTable *c = cfg_store_table(m->store);
    float cap = UI_TAB_KEY + UI_TAB_KEY_GAP, room = right - left - 2 * cap, sum = 0, n = (float)m->ntabs;
    t->size = UI_TAB_SIZE * v->k;
    UiStyle st = ui_v_style(t->size, UI_BOLD, UI_C_INK);   // the bold face's widths: a tab keeps its size when chosen
    for (int i = 0; i < m->ntabs; i++) sum += t->w[i] = ui_text_width(v->l, ui_str(c->pages[m->tabs[i]].label), &st);
    float least = sum + 2 * n * UI_TAB_PAD_MIN + (n - 1) * UI_TAB_GAP, k = 1;
    if (least > room) k = fmaxf((room - (least - sum)) / sum, 0.4f) * 0.99f;
    t->size *= k, sum *= k;
    t->pad = fminf((room - sum - (n - 1) * UI_TAB_GAP) / (2 * n), UI_TAB_PAD);
    float all = (n - 1) * UI_TAB_GAP;
    for (int i = 0; i < m->ntabs; i++) all += t->w[i] = t->w[i] * k + 2 * t->pad;
    float x = v->f.screen.x + (v->f.screen.w - all) * 0.5f;
    t->x = fminf(fmaxf(x, left + cap), right - cap - all);
    return room - least;
}

// The key or the button that changes tabs, beside them.
static void tab_key(UiView *v, float x, float cy, int next) {
    if (!keyboard(v)) {
        ui_icon(v->l, x + UI_TAB_KEY * 0.5f, cy, next ? 0xE0E5 : 0xE0E4, v->o->family, v->o->position, NULL, 38,
                UI_C_SAND);
        return;
    }
    UiRect r = {x + (next ? 0 : UI_TAB_KEY - 32), cy - 16, 32, 32};
    UiStyle st = ui_v_style(18, UI_BOLD, UI_C_INK);
    ui_round_rect(v->l, r, 6, UI_C_SUNKEN);
    ui_round_border(v->l, r, 6, 1, UI_C_BORDER);
    ui_text_fit(v->l, r.x, ui_baseline_centred(cy, &st), r.w, next ? "E" : "Q", &st, UI_CENTRE);
}

static float tabs(UiView *v, const Tabs *t, float cy) {
    UiMenu *m = v->m;
    const CfgTable *c = cfg_store_table(m->store);
    float x = t->x;
    tab_key(v, x - UI_TAB_KEY_GAP - UI_TAB_KEY, cy, 0);
    for (int i = 0; i < m->ntabs; i++) {
        UiRect r = {x, cy - UI_TAB_H * 0.5f, t->w[i], UI_TAB_H};
        int on = i == m->tab;
        if (on || ui_v_over(v, r)) ui_round_rect(v->l, r, UI_R_TAB, on ? UI_C_TAB : UI_C_TAB_HOVER);
        UiStyle st = ui_v_style(t->size, on ? UI_BOLD : UI_REGULAR, on ? UI_C_INK : UI_C_SAND);
        ui_text_fit(v->l, r.x, ui_baseline_centred(cy, &st), r.w, ui_str(c->pages[m->tabs[i]].label), &st, UI_CENTRE);
        ui_v_hit(v, r, UI_HIT_TAB, i);
        x += r.w + UI_TAB_GAP;
    }
    x += UI_TAB_KEY_GAP - UI_TAB_GAP;
    tab_key(v, x, cy, 1);
    return x + UI_TAB_KEY;
}

static const char NAME[] = "MTF Recomp";
static const UiStyle NAME_STYLE = {UI_NAME_SIZE, UI_REGULAR, UI_NAME_TRACK, 0, UI_C_INK, UI_FONT_DISPLAY};

static float middle(const UiFrame *f) { return f->banner.y + (UI_RIBBON_H + f->banner.h) * 0.5f; }

float ui_view_banner(UiList *l, const UiFrame *f, int name) {
    static const uint32_t RIBBON[] = UI_RIBBON;
    enum { PARTS = sizeof RIBBON / sizeof *RIBBON };
    UiRect b = f->banner;
    ui_rect(l, b, UI_C_BACKDROP);
    for (int i = 0; i < PARTS; i++)
        ui_rect(l, (UiRect){b.x + b.w * (float)i / PARTS, b.y, b.w / PARTS, UI_RIBBON_H}, RIBBON[i]);
    float x = b.x + f->margin, cy = middle(f);
    if (ui_logo_present()) {
        ui_logo(l, (UiRect){x, cy - UI_LOGO * 0.5f, UI_LOGO, UI_LOGO});
        x += UI_LOGO + UI_LOGO_GAP;
    }
    return name ? x + ui_text(l, x, ui_baseline_centred(cy, &NAME_STYLE), NAME, &NAME_STYLE) + UI_LOGO_GAP : x;
}

static void banner(UiView *v) {
    UiList *l = v->l;
    UiRect b = v->f.banner;
    Tabs t;
    float right = b.x + b.w - v->f.margin, cy = middle(&v->f);
    float left = b.x + v->f.margin + (ui_logo_present() ? UI_LOGO + UI_LOGO_GAP : 0);
    // a small window: the logo alone, the tabs in the name's place too
    int name = place_tabs(v, left + ui_text_width(l, NAME, &NAME_STYLE) + UI_LOGO_GAP, right, &t) >= 0;
    if (!name) place_tabs(v, left, right, &t);
    ui_view_banner(l, &v->f, name);
    float after = tabs(v, &t, cy) + 2 * UI_LOGO_GAP;
    UiStyle ver = ui_v_style(20, UI_REGULAR, UI_C_MUTED);
    float w = ui_text_width(l, v->m->about.version, &ver);
    if (after + w <= right) ui_text(l, right - w, ui_baseline_centred(cy, &ver), v->m->about.version, &ver);
}

// ---- the hint bar: what the keys or the controller's buttons do here
typedef enum { HINT_DEFAULT, HINT_RESTORE, HINT_CHOOSE, HINT_CHANGE, HINT_SELECT, HINT_TABS, HINT_BACK, HINTS } Hint;
static const struct {
    const char *text, *key, *key2;   // the keyboard's keys ("": two arrows)
    uint32_t cp, cp2;                // the controller's buttons (0: two arrows)
} HINT[HINTS] = {
    [HINT_DEFAULT] = {"ui.prompt.default", "Backspace", NULL, 0xE0E2, 0},
    [HINT_RESTORE] = {"ui.prompt.restore", "R", NULL, 0xE0E3, 0},
    [HINT_CHOOSE] = {"ui.prompt.choose", "", NULL, 0, 0},
    [HINT_CHANGE] = {"ui.prompt.change", "", NULL, 0, 0},
    [HINT_SELECT] = {"ui.prompt.select", "Enter", NULL, 0xE0E0, 0},
    [HINT_TABS] = {"ui.prompt.tabs", "Q", "E", 0xE0E4, 0xE0E5},
    [HINT_BACK] = {"ui.prompt.back", "Esc", NULL, 0xE0E1, 0},
};

static int hints(const UiView *v, Hint *out) {
    const UiMenu *m = v->m;
    int n = 0, f = m->level[m->depth - 1].focus;
    if (m->dialog == UI_DLG_KEY || m->dialog == UI_DLG_BUTTON) return 0;   // every key is an answer; the text says how
    if (m->dialog || m->list_open) return out[0] = HINT_CHOOSE, out[1] = HINT_SELECT, out[2] = HINT_BACK, 3;
    if (ui_menu_has_default(m, f)) out[n++] = HINT_DEFAULT;
    if (ui_menu_page_kind(m) == UI_PAGE_TABLE && m->depth == 1) out[n++] = HINT_RESTORE;
    out[n++] = HINT_CHOOSE;
    if (ui_menu_has_change(m, f)) out[n++] = HINT_CHANGE;
    out[n++] = HINT_SELECT, out[n++] = HINT_TABS, out[n++] = HINT_BACK;
    return n;
}

// One key or button at x: its width; drawn when `draw`.
static float hint_key(UiView *v, float x, float cy, float k, Hint h, const char *key, uint32_t cp, int draw) {
    UiList *l = v->l;
    if (cp && !keyboard(v)) {
        if (draw) ui_icon(l, x + 15 * k, cy, cp, v->o->family, v->o->position, NULL, 32 * k, UI_C_SAND);
        return 30 * k;
    }
    UiStyle st = ui_v_style(16 * k, UI_BOLD, UI_C_SAND_INK);
    float w = fmaxf(key && key[0] ? ui_text_width(l, key, &st) + 12 * k : 44 * k, 30 * k);
    if (!draw) return w;
    ui_round_rect(l, (UiRect){x, cy - 15 * k, w, 30 * k}, UI_R_ROW * k, UI_C_SAND);
    if (key && key[0]) {
        ui_text(l, x + (w - ui_text_width(l, key, &st)) * 0.5f, ui_baseline_centred(cy, &st), key, &st);
        return w;
    }
    int across = h == HINT_CHANGE;
    ui_v_arrow(l, x + 13 * k, cy, 20 * k, across ? 1 : 2, UI_C_SAND_INK);   // left, or up
    ui_v_arrow(l, x + w - 13 * k, cy, 20 * k, across ? 3 : 0, UI_C_SAND_INK);
    return w;
}

// The hints from x on at k times their size: where they end.
static float hint_run(UiView *v, const Hint *h, int n, float x, float cy, float k, int draw) {
    UiStyle st = ui_v_style(UI_HINT_SIZE * k, UI_REGULAR, UI_C_SAND);
    for (int i = 0; i < n; i++) {
        const char *key2 = HINT[h[i]].key2;
        x += hint_key(v, x, cy, k, h[i], HINT[h[i]].key, HINT[h[i]].cp, draw);
        if (key2) x += 4 * k + hint_key(v, x + 4 * k, cy, k, h[i], key2, HINT[h[i]].cp2, draw);
        x += 8 * k;
        const char *text = ui_str(h[i] == HINT_BACK && v->m->depth == 1 && !v->m->dialog && !v->m->list_open
                                      ? "ui.prompt.close" : HINT[h[i]].text);
        x += draw ? ui_text(v->l, x, ui_baseline_centred(cy, &st), text, &st) : ui_text_width(v->l, text, &st);
        if (i + 1 < n) x += UI_EDGE * k;
    }
    return x;
}

static void hint_bar(UiView *v) {
    UiRect b = v->f.bar;
    Hint h[HINTS];
    int n = hints(v, h);
    if (b.y >= v->f.screen.y + v->f.screen.h - 0.5f) return;
    ui_rect(v->l, b, UI_C_BACKDROP);
    float x = b.x + UI_EDGE, room = b.w - 2 * UI_EDGE, w = hint_run(v, h, n, 0, 0, 1, 0);
    hint_run(v, h, n, x, b.y + b.h * 0.5f, w > room ? room / w * 0.99f : 1, 1);   // a long language: all smaller
}

void ui_view_draw(UiList *l, UiMenu *m, const UiViewOptions *o) {
    UiView v = {.l = l, .m = m, .o = o, .k = ui_frame_text()};
    ui_frame(l, ui_motion(&m->bar, o->pointer ? 0.0f : 1.0f, o->now_ns), &v.f);
    m->nhits = 0;
    v.view = v.f.screen;
    banner(&v);
    ui_shadow(l, v.f.card, UI_R_CARD, 6, 24, UI_C_SHADOW);
    ui_round_rect(l, v.f.card, UI_R_CARD, UI_C_CARD);
    if (m->dialog) {
        m->nhits = 0;   // the question takes the mouse
        ui_v_question(&v);
    } else {
        ui_v_list(&v);
        ui_v_help(&v);
        ui_v_options(&v);
    }
    hint_bar(&v);
    ui_clip_none(l);
}
