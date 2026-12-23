// The settings menu drawn (see ui_view.h), after the mock's layout (ui_theme.h names its measures).
// doc: docs/dev/reference/ui.md#the-view
#include "ui_view.h"

#include <stdio.h>
#include <string.h>

#include "input/pad_map.h"
#include "ui_hd.h"
#include "ui_image.h"
#include "ui_strings.h"
#include "ui_text.h"
#include "ui_theme.h"

typedef struct {
    UiRect s;                        // the window in virtual units
    float x0, x1;                    // the content's left and right (the page's padding inside)
    float head_top, tabs_top, line_y, body_top, body_bottom, foot_y;
    float list_x, list_w, detail_x, detail_w;
} Layout;

static UiStyle style(float size, UiWeight w, float track, int upper, uint32_t rgba) {
    return (UiStyle){size, w, track, upper, rgba};
}

// The same theme and text atlas as the settings menu. The view is fully opaque: the game
// has not supplied a picture yet. Return the space left between label and value for the fit test.
// doc: docs/dev/reference/ui.md#the-view
float ui_view_preparing(UiList *l, float percent) {
    if (percent > 100) percent = 100;
    UiRect screen = ui_screen(l);
    ui_rect_vgrad(l, screen, UI_HEX(0x121720, 255), UI_HEX(0x080a0e, 255));
    ui_logo(l, (UiRect){888, 315, 144, 144});
    UiStyle name = style(20, UI_BOLD, 5, 1, UI_C_DIM);
    const char *brand = "MTF Recomp · v2";
    ui_text(l, 960 - ui_text_width(l, brand, &name) / 2, 510, brand, &name);
    UiStyle heading = style(35, UI_SEMIBOLD, 0, 0, UI_C_TEXT);
    UiStyle value = style(35, UI_BOLD, 0, 0, UI_C_BALL);
    char number[12];
    snprintf(number, sizeof number, "%u%%", (unsigned)percent);
    float right = 1320 - ui_text_width(l, number, &value);
    float left = 600 + ui_text(l, 600, 632, ui_str("ui.preparing"), &heading);
    ui_text(l, right, 632, number, &value);
    ui_round_rect(l, (UiRect){600, 666, 720, 9}, 4, UI_C_TRACK);
    float filled = 720.0f * percent / 100;
    if (filled > 0) ui_round_rect(l, (UiRect){600, 666, filled, 9}, 4, UI_C_BALL);
    ui_circle(l, 600 + filled, 670.5f, 8, UI_C_BALL);
    return right - left;
}

static void hit(UiMenu *m, UiRect r, UiHitKind k, int arg) {
    if (m->nhits < (int)(sizeof m->hits / sizeof m->hits[0]))
        m->hits[m->nhits++] = (UiHit){r.x, r.y, r.w, r.h, (uint8_t)k, (int16_t)arg};
}

static Layout layout(const UiList *l) {
    Layout L;
    L.s = ui_screen(l);
    L.x0 = L.s.x + UI_PAD_X, L.x1 = L.s.x + L.s.w - UI_PAD_X;
    L.head_top = L.s.y + UI_HEAD_TOP;
    L.tabs_top = L.head_top + 51.0f + UI_HEAD_BOTTOM;   // the title block is 51 high (small line, 2, h1)
    L.line_y = L.tabs_top + UI_TAB_PAD_TOP + 19.0f + UI_TAB_PAD_BOTTOM;
    L.body_top = L.line_y + 1.0f + UI_BODY_TOP;
    L.foot_y = L.s.y + L.s.h - UI_FOOT_BOTTOM - UI_KEY - UI_FOOT_TOP;
    L.body_bottom = L.foot_y - UI_FOOT_MARGIN;
    float w = L.x1 - L.x0 - UI_BODY_GAP;
    L.list_x = L.x0, L.list_w = w * UI_LIST_SHARE / (UI_LIST_SHARE + 1.0f);
    L.detail_x = L.list_x + L.list_w + UI_BODY_GAP, L.detail_w = L.x1 - L.detail_x;
    return L;
}

// ---- the shade over the game: darker at the left, and the vignette
static void shade(UiList *l, const Layout *L) {
    UiRect s = L->s, a = {s.x, s.y, s.w * 0.55f, s.h}, b = {s.x + s.w * 0.55f, s.y, s.w * 0.45f, s.h};
    ui_rect_hgrad(l, a, UI_C_SHADE0, UI_C_SHADE1);
    ui_rect_hgrad(l, b, UI_C_SHADE1, UI_C_SHADE2);
    float cx = s.x + s.w * 0.5f, cy = s.y + s.h * 0.4f, rx = s.w * 1.2f, ry = s.h * 0.9f;
    ui_ellipse_ring(l, cx, cy, rx * 0.55f, ry * 0.55f, rx, ry, UI_C_VIGNETTE & 0xffffffu, UI_C_VIGNETTE);
}

// ---- header: the logo, "MTF RECOMP · V2", the title; the breadcrumbs at the right
static void header(UiList *l, UiMenu *m, const Layout *L, const UiViewOptions *o) {
    float top = L->head_top, x = L->x0;
    if (ui_logo_present()) {
        ui_logo(l, (UiRect){x, top + 2.5f, UI_LOGO, UI_LOGO});
        x += UI_LOGO + UI_LOGO_GAP;
    }
    UiStyle sm = style(UI_SMALL_SIZE, UI_BOLD, UI_SMALL_TRACK, 1, UI_C_DIM);
    ui_text(l, x, ui_baseline_centred(top + 7.5f, &sm), "MTF Recomp · v2", &sm);
    UiStyle h1 = style(UI_H1_SIZE, UI_EXTRABOLD, UI_H1_TRACK, 1, UI_C_TEXT);
    float room = x + ui_text(l, x, ui_baseline_centred(top + 34.0f, &h1), ui_str("ui.title"), &h1) + 32;
    const CfgTable *t = cfg_store_table(m->store);
    char path[256];
    size_t n = 0;
    path[0] = 0;
    for (int d = 0; d < m->depth && n < sizeof path; d++)
        n += (size_t)snprintf(path + n, sizeof path - n, "%s%s", d ? " › " : "", ui_str(t->pages[m->level[d].page].label));
    UiStyle cr = style(UI_CRUMB_SIZE, UI_REGULAR, UI_CRUMB_TRACK, 1, UI_C_FAINT);
    UiStyle cb = style(UI_CRUMB_SIZE, UI_BOLD, UI_CRUMB_TRACK, 1, UI_C_DIM);
    const char *state = ui_str(o->paused ? "ui.crumb.paused" : "ui.crumb.running");
    char lead[96];
    snprintf(lead, sizeof lead, "%s · ", state);
    float wb = ui_text_width(l, path, &cb), wl = ui_text_width(l, lead, &cr), base = ui_baseline_centred(top + 43, &cr);
    ui_clip(l, (UiRect){room, top, L->x1 - room + 2, 60});   // the crumbs never over the title (ui-menu-fit)
    ui_text(l, L->x1 - wb - wl, base, lead, &cr);
    ui_text(l, L->x1 - wb, base, path, &cb);
    ui_clip_none(l);
}

// A bump: the tab-switch button's icon (L / R, or the key Q / E), with the mock's light chip behind a key name.
static float bump(UiList *l, float x, float cy, int right, const UiViewOptions *o) {
    if (o->family && !strcmp(o->family, "keyboard")) {
        float w = ui_icon(l, x + 14, cy, 0, NULL, 0, right ? "E" : "Q", 28, UI_C_BUMP_BG);
        return w > 0 ? w : 28;
    }
    float w = ui_icon(l, x + 16, cy, right ? 0xE0E5 : 0xE0E4, o->family, o->position, NULL, 30, UI_C_BUMP_BG);
    return w > 0 ? w : 32;
}

static void tabs(UiList *l, UiMenu *m, const Layout *L, const UiViewOptions *o) {
    const CfgTable *t = cfg_store_table(m->store);
    float cy = L->tabs_top + UI_TAB_PAD_TOP + 9.5f, x = L->x0;
    x += bump(l, x, cy - 5, 0, o) + 14;
    UiStyle on = style(UI_TAB_SIZE, UI_BOLD, UI_TAB_TRACK, 1, UI_C_TEXT), off = on;
    off.rgba = UI_C_DIM;
    for (int i = 0; i < m->ntabs; i++) {
        const char *label = ui_str(t->pages[m->tabs[i]].label);
        float w = ui_text_width(l, label, &on) + 2 * UI_TAB_PAD_X;
        if (i == m->tab)
            ui_round_rect(l, (UiRect){x, cy - 18, w, 36}, 6, UI_RGBA(255, 178, 58, 30));
        ui_text(l, x + UI_TAB_PAD_X, ui_baseline_centred(cy, &on), label, i == m->tab ? &on : &off);
        if (i == m->tab) {
            UiRect u = {x + UI_TAB_LINE_INSET, L->line_y - 1, w - 2 * UI_TAB_LINE_INSET, 3};
            ui_glow(l, u, 14, ui_alpha(UI_C_FLAME_GLOW, 0.7f));
            ui_rect_hgrad(l, u, UI_C_FLAME1, UI_C_FLAME2);
        }
        hit(m, (UiRect){x, L->tabs_top, w, L->line_y - L->tabs_top}, UI_HIT_TAB, i);
        x += w + UI_TAB_GAP;
    }
    bump(l, x + 8, cy - 5, 1, o);
    ui_rect(l, (UiRect){L->x0, L->line_y, L->x1 - L->x0, 1}, UI_C_LINE);
}

// ---- the list
static float item_height(const UiMenu *m, int i, int first) {
    if (m->items[i].kind == UI_IT_SEAT) return 78;
    if (m->items[i].kind == UI_IT_SECTION || m->items[i].kind == UI_IT_HD_HEAD ||
        m->items[i].kind == UI_IT_ORDER_HEAD)
        return (first ? 0 : UI_SEC_TOP) + 15.0f + UI_SEC_BOTTOM;
    return UI_ROW_H;
}

// The page's notice (the Advanced tab's warning) at the list's top; its height (0 without one).
static float notice(UiList *l, UiMenu *m, const Layout *L, float y, int draw) {
    const char *key = cfg_store_table(m->store)->pages[ui_menu_page(m)].notice;
    if (!key) return 0;
    UiStyle p = style(UI_P_SIZE - 1, UI_REGULAR, 0, 0, UI_C_AMBER);
    int lines = ui_text_wrap(l, L->list_x + 18, y + 10, L->list_w - 36, UI_P_LINE - 2, 0, ui_str(key), &p, draw);
    float h = (float)lines * (UI_P_LINE - 2) + 20;
    if (draw) ui_rect(l, (UiRect){L->list_x, y, 3, h}, UI_C_AMBER);
    return h + 14;
}

// Lays the items out (UiMenu.item_y / item_h), keeps the focus in view and the scroll in range.
static float place(UiList *l, UiMenu *m, const Layout *L) {
    float y = notice(l, m, L, 0, 0);
    for (int i = 0; i < m->nitems; i++) {
        m->item_y[i] = y, m->item_h[i] = item_height(m, i, i == 0);
        y += m->item_h[i];
    }
    m->list_view_h = L->body_bottom - L->body_top, m->list_full_h = y;
    UiLevel *lv = &m->level[m->depth - 1];
    int f = lv->focus;
    if (m->follow && f >= 0 && f < m->nitems) {
        int titled = f > 0 && (m->items[f - 1].kind == UI_IT_SECTION || m->items[f - 1].kind == UI_IT_HD_HEAD ||
                               m->items[f - 1].kind == UI_IT_ORDER_HEAD);
        float top = titled ? m->item_y[f - 1] : m->item_y[f];
        if (top - lv->scroll < 0) lv->scroll = top;
        if (m->item_y[f] + m->item_h[f] - lv->scroll > m->list_view_h)
            lv->scroll = m->item_y[f] + m->item_h[f] - m->list_view_h;
    }
    float max = y - m->list_view_h;
    if (lv->scroll > max) lv->scroll = max;
    if (lv->scroll < 0) lv->scroll = 0;
    return lv->scroll;
}

static void title_line(UiList *l, const Layout *L, int first, float y, const char *label) {
    UiStyle st = style(UI_SEC_SIZE, UI_EXTRABOLD, UI_SEC_TRACK, 1, UI_C_FLAME2);
    // Long translated headings (in particular the HD controller hint) need less letter spacing.
    float width = ui_text_width(l, label, &st);
    if (width > L->list_w - UI_SEC_GAP) st.tracking = 1;
    float top = y + (first ? 0 : UI_SEC_TOP);
    float w = ui_text(l, L->list_x, ui_baseline_centred(top + 7.5f, &st), label, &st);
    ui_rect(l, (UiRect){L->list_x + w + UI_SEC_GAP, top + 7, L->list_x + L->list_w - (L->list_x + w + UI_SEC_GAP), 1},
            UI_C_LINE);
}

static void section(UiList *l, UiMenu *m, const Layout *L, int i, float y) {
    title_line(l, L, i == 0, y, ui_str(cfg_store_table(m->store)->sections[m->items[i].index].label));
}

// HD rumble's page (ui_hd.c): a card's title like a section's; an option or an action like a row (an action's value
// at the right, as a link's; the status line and the credit as facts).
static void hd_head(UiList *l, UiMenu *m, const Layout *L, int i, float y) {
    char title[160];
    ui_hd_head(m, m->items[i].index, title, sizeof title);
    title_line(l, L, i == 0, y, title);
}

// Where a column of facts' values starts: `least` from the labels' edge, or further when the menu's language has a
// wider label among `keys` (a translated label never runs into its value).
static float label_column(const UiList *l, const char *const *keys, int n, const UiStyle *st, float least) {
    float w = least;
    for (int i = 0; i < n; i++) {
        float t = ui_text_width(l, ui_str(keys[i]), st) + 24;
        w = t > w ? t : w;
    }
    return w;
}

// The value column of a choice or a toggle: ‹ value ›.
static void value_arrows(UiList *l, UiMenu *m, UiRect v, int i, const char *text, int focus) {
    UiStyle ar = style(UI_ARROW_SIZE, UI_REGULAR, 0, 0, focus ? UI_C_BALL : UI_C_FAINT);
    UiStyle vt = style(UI_ROW_SIZE, UI_SEMIBOLD, 0, 0, UI_C_TEXT);
    float cy = v.y + v.h * 0.5f;
    ui_text(l, v.x + 4, ui_baseline_centred(cy, &ar), "‹", &ar);
    ui_text(l, v.x + v.w - 12, ui_baseline_centred(cy, &ar), "›", &ar);
    ui_clip(l, (UiRect){v.x + UI_ARROW_W + 6, v.y, v.w - 2 * UI_ARROW_W - 12, v.h});
    float w = ui_text_width(l, text, &vt);
    ui_text(l, v.x + (v.w - w) * 0.5f, ui_baseline_centred(cy, &vt), text, &vt);
    hit(m, (UiRect){v.x, v.y, 48, v.h}, UI_HIT_LEFT, i);
    hit(m, (UiRect){v.x + v.w - 48, v.y, 48, v.h}, UI_HIT_RIGHT, i);
}

static void value_slider(UiList *l, UiMenu *m, UiRect v, int i, const CfgRow *r, const char *value) {
    long long lo = r->lo, hi = r->hi > r->lo ? r->hi : r->lo + 1, x = 0, d = 0;
    sscanf(value, "%lld", &x);
    sscanf(cfg_store_default(m->store, r->option), "%lld", &d);
    float k = (float)(x - lo) / (float)(hi - lo), kd = (float)(d - lo) / (float)(hi - lo);
    k = k < 0 ? 0 : k > 1 ? 1 : k, kd = kd < 0 ? 0 : kd > 1 ? 1 : kd;
    UiRect bar = {v.x, v.y + v.h * 0.5f - UI_BAR_H * 0.5f, v.w - UI_NUM_W - 12, UI_BAR_H};
    ui_rect(l, bar, UI_C_TRACK);
    ui_rect_hgrad(l, (UiRect){bar.x, bar.y, bar.w * k, bar.h}, UI_C_FLAME1, UI_C_FLAME2);
    float mx = bar.x + bar.w * kd;
    const float tri[6] = {mx - 4, bar.y + 14, mx + 4, bar.y + 14, mx, bar.y + 9};
    ui_convex(l, tri, 3, UI_C_DIM, 1);
    ui_rect(l, (UiRect){bar.x + bar.w * k - 2, bar.y - 5, 4, 14}, UI_C_TEXT);
    UiStyle num = style(UI_ROW_SIZE, UI_SEMIBOLD, 0, 0, UI_C_TEXT);
    char text[64];
    ui_menu_value_text(m, r - cfg_store_table(m->store)->rows, text, sizeof text);
    ui_text(l, v.x + v.w - ui_text_width(l, text, &num), ui_baseline_centred(v.y + v.h * 0.5f, &num), text, &num);
    hit(m, (UiRect){bar.x, v.y, bar.w, v.h}, UI_HIT_SLIDER, i);
}

static void value_link(UiList *l, UiRect v, const char *text) {
    UiStyle st = style(UI_ROW_SIZE, UI_REGULAR, 0, 0, UI_C_DIM);
    char s[200];
    snprintf(s, sizeof s, "%s%s›", text, text[0] ? "  " : "");
    ui_text(l, v.x + v.w - ui_text_width(l, s, &st), ui_baseline_centred(v.y + v.h * 0.5f, &st), s, &st);
}

// The row's left side: the changed dot, the label, the restart tag; returns the label's style colour used.
static void row_name(UiList *l, UiRect r, const char *label, int changed, int restart, int focus) {
    float x = r.x + UI_ROW_PAD, cy = r.y + r.h * 0.5f;
    if (changed) {
        ui_glow(l, (UiRect){x, cy - 3, 6, 6}, 6, UI_RGBA(255, 90, 31, 120));
        ui_circle(l, x + 3, cy, 3, UI_C_FLAME2);
        x += UI_MOD_DOT + 12;
    }
    UiStyle st = style(UI_ROW_SIZE, UI_REGULAR, 0, 0, focus ? UI_RGBA(255, 255, 255, 255) : UI_C_ROW_TEXT);
    x += ui_text(l, x, ui_baseline_centred(cy, &st), label, &st) + 12;
    if (!restart) return;
    UiStyle tg = style(UI_TAG_SIZE, UI_EXTRABOLD, UI_TAG_TRACK, 1, UI_C_TAG_TEXT);
    const char *t = ui_str("ui.tag.restart");
    float w = ui_text_width(l, t, &tg) + 14;
    ui_round_rect(l, (UiRect){x, cy - 9, w, 18}, 3, UI_C_AMBER);
    ui_text(l, x + 7, ui_baseline_centred(cy, &tg), t, &tg);
}

// A row's frame: the focus's highlight and bar, the line under it; the value column's rectangle.
static UiRect row_frame(UiList *l, UiMenu *m, UiRect r, int i, int focus) {
    if (focus) {
        ui_rect_hgrad(l, r, UI_C_FOCUS0, UI_C_FOCUS1);
        ui_glow(l, (UiRect){r.x, r.y, UI_FOCUS_BAR, r.h}, 12, UI_RGBA(201, 242, 61, 150));
        ui_rect(l, (UiRect){r.x, r.y, UI_FOCUS_BAR, r.h}, UI_C_BALL);
    } else {
        ui_rect(l, (UiRect){r.x, r.y + r.h - 1, r.w, 1}, UI_C_ROW_LINE);
    }
    hit(m, r, UI_HIT_ITEM, i);
    return (UiRect){r.x + r.w - UI_ROW_PAD - UI_VALUE_W, r.y, UI_VALUE_W, r.h};
}

static void value_toggle(UiList *l, UiRect v, const char *text, int on) {
    float cy = v.y + v.h * 0.5f, x = v.x + v.w - 60;
    UiStyle st = style(UI_ROW_SIZE, UI_SEMIBOLD, 0, 0, on ? UI_C_BALL : UI_C_ROW_TEXT);
    ui_text(l, x - 16 - ui_text_width(l, text, &st), ui_baseline_centred(cy, &st), text, &st);
    ui_round_rect(l, (UiRect){x, cy - 11, 46, 22}, 11, on ? UI_C_BALL : UI_C_FAINT);
    ui_circle(l, x + (on ? 35 : 11), cy, 8, on ? UI_C_KEY_TEXT : UI_C_TEXT);
}

// doc: docs/dev/reference/ui.md#session-order
static void seat_row(UiList *l, UiMenu *m, UiRect r, int i, int focus) {
    int seat = m->items[i].index;
    const InputSeat *s = &m->seats.seat[seat];
    int selected = m->moving == seat + 1;
    float cy = r.y + r.h * 0.5f;
    static const uint32_t colors[INPUT_PLAYERS] = {UI_HEX(0xff8862, 255), UI_HEX(0x70caff, 255),
                                                  UI_HEX(0xffd065, 255), UI_HEX(0x89e6b2, 255)};
    uint32_t color = s->occupied ? colors[seat] : UI_C_DIM;
    row_frame(l, m, r, i, focus);
    if (selected) ui_rect(l, r, UI_RGBA(201, 242, 61, 46));
    char number[8], label[90];
    snprintf(number, sizeof number, "%d", seat + 1);
    ui_strf(label, sizeof label, "ui.applet.player", "n", number, NULL);
    UiStyle name = style(20, UI_BOLD, 0, 0, color);
    UiStyle device = style(UI_ROW_SIZE, UI_REGULAR, 0, 0, s->occupied ? UI_C_TEXT : UI_C_DIM);
    float x = r.x + 38;
    if (s->pressed) ui_circle(l, x, cy, 24, UI_C_TEXT);
    ui_circle(l, x, cy, 19, color);
    UiStyle num = style(20, UI_EXTRABOLD, 0, 0, UI_C_KEY_TEXT);
    ui_text(l, x - ui_text_width(l, number, &num) * 0.5f, ui_baseline_centred(cy, &num), number, &num);
    ui_text(l, r.x + 74, ui_baseline_centred(cy, &name), label, &name);
    float dx = r.x + 96 + ui_text_width(l, label, &name);
    const char *name_text = s->occupied ? s->name : ui_str("player.choice.none");
    float room = r.x + r.w - dx - 60;
    ui_clip(l, (UiRect){dx, r.y, room, r.h});
    int lines = ui_text_wrap(l, dx, 0, room, 20, 2, name_text, &device, 0);
    ui_text_wrap(l, dx, cy - 10 * lines, room, 20, 2, name_text, &device, 1);
    ui_clip(l, r);
    if (selected || s->pressed) ui_circle(l, r.x + r.w - 30, cy, 7, selected ? UI_C_BALL : color);
    else if (s->movable) {
        UiStyle arrow = style(24, UI_BOLD, 0, 0, UI_C_DIM);
        ui_text(l, r.x + r.w - 36, ui_baseline_centred(cy, &arrow), "\xe2\x80\xba", &arrow);
    }
}

static void row(UiList *l, UiMenu *m, UiRect r, int i, int focus) {
    const CfgRow *cr = &cfg_store_table(m->store)->rows[m->items[i].index];
    CfgRowState st;
    cfg_menu_row_state(m->store, m->items[i].index, &st);
    UiRect v = row_frame(l, m, r, i, focus);
    ui_clip(l, (UiRect){r.x, r.y, v.x - r.x - 8, r.h});
    float in = cr->flags & CFG_ROW_UNDER ? UI_UNDER_INDENT : 0;   // a row a preset sets: under it
    int changed = (cr->option >= 0 || cr->preset) && !st.at_default;
    row_name(l, (UiRect){r.x + in, r.y, r.w - in, r.h}, ui_str(cr->label), changed, st.pending_restart, focus);
    ui_clip(l, v);
    char text[256];
    ui_menu_value_text(m, m->items[i].index, text, sizeof text);
    if (cr->kind == CFG_KIND_TOGGLE) value_toggle(l, v, text, strcmp(st.value, "0") != 0);
    else if (cr->kind == CFG_KIND_LINK) value_link(l, v, text);
    else if (cr->kind == CFG_KIND_SLIDER) value_slider(l, m, v, i, cr, st.value);
    else value_arrows(l, m, v, i, text, focus);
}

// A row of the keyboard's keys or of a gamepad's buttons: the game's button, and what presses it.
static void key_row(UiList *l, UiMenu *m, UiRect r, int i, int focus) {
    char label[96], keys[128];
    snprintf(label, sizeof label, "ui.target.%s", pad_map_target_name(m->items[i].index));
    int def = m->items[i].kind == UI_IT_BUTTON ? ui_menu_button_name(m, m->items[i].index, keys, sizeof keys) :
                                                 ui_menu_key_names(m, m->items[i].index, keys, sizeof keys);
    UiRect v = row_frame(l, m, r, i, focus);
    row_name(l, r, ui_str(label), !def, 0, focus);
    ui_clip(l, v);
    UiStyle st = style(UI_ROW_SIZE, UI_SEMIBOLD, 0.5f, 0, UI_C_TEXT);
    float w = ui_text_width(l, keys, &st);
    ui_text(l, v.x + (v.w - w) * 0.5f, ui_baseline_centred(v.y + v.h * 0.5f, &st), keys, &st);
}

static void amiibo_row(UiList *l, UiMenu *m, UiRect r, int i, int focus) {
    char model[96];
    int k = m->items[i].index;
    const char *name = k < 0 ? ui_str("ui.amiibo.remove") : ui_menu_amiibo(m, k, model, sizeof model);
    const char *held = ui_menu_amiibo_held(m);
    UiRect v = row_frame(l, m, r, i, focus);
    ui_clip(l, (UiRect){r.x, r.y, v.x - r.x - 8, r.h});
    row_name(l, r, name ? name : "", k >= 0 && held && name && !strcmp(held, name), 0, focus);
    ui_clip(l, v);
    UiStyle st = style(UI_ROW_SIZE - 2, UI_REGULAR, 0, 0, UI_C_DIM);
    const char *t = k < 0 ? (held ? held : ui_str("ui.amiibo.nothing")) : model;
    ui_text(l, v.x + v.w - ui_text_width(l, t, &st), ui_baseline_centred(v.y + v.h * 0.5f, &st), t, &st);
}

static void fact_row(UiList *l, UiMenu *m, UiRect r, int i) {
    static const char *const KEYS[UI_FACTS] = {"ui.about.version", "ui.about.gpu", "ui.about.driver",
                                               "ui.about.data", "ui.about.settings", "ui.about.licences-label"};
    UiStyle lab = style(UI_FACT_LABEL_SIZE, UI_EXTRABOLD, UI_FACT_LABEL_TRACK, 1, UI_C_FAINT);
    UiStyle val = style(UI_FACT_SIZE + 1, UI_REGULAR, 0, 0, UI_C_ROW_TEXT);
    char text[600];
    ui_menu_fact(m, (UiFact)m->items[i].index, text, sizeof text);
    float col = UI_ROW_PAD + label_column(l, KEYS, UI_FACTS, &lab, 240 - UI_ROW_PAD);
    ui_rect(l, (UiRect){r.x, r.y + r.h - 1, r.w, 1}, UI_C_ROW_LINE);
    ui_clip(l, (UiRect){r.x, r.y, col - 8, r.h});   // the label within its column
    ui_text(l, r.x + UI_ROW_PAD, ui_baseline_centred(r.y + r.h * 0.5f, &lab), ui_str(KEYS[m->items[i].index]), &lab);
    ui_clip(l, (UiRect){r.x + col, r.y, r.w - col, r.h});
    ui_text(l, r.x + col, ui_baseline_centred(r.y + r.h * 0.5f, &val), text, &val);
}

static void hd_row(UiList *l, UiMenu *m, UiRect r, int i, int focus) {
    char label[160], value[256];
    int idx = m->items[i].index, arrows = ui_hd_texts(m, idx, label, sizeof label, value, sizeof value);
    if (!ui_hd_focusable(idx)) {   // the status line and the credit: facts
        UiStyle lab = style(UI_FACT_LABEL_SIZE, UI_EXTRABOLD, UI_FACT_LABEL_TRACK, 1, UI_C_FAINT);
        UiStyle val = style(UI_FACT_SIZE + 1, UI_REGULAR, 0, 0, UI_C_ROW_TEXT);
        ui_rect(l, (UiRect){r.x, r.y + r.h - 1, r.w, 1}, UI_C_ROW_LINE);
        float x = r.x + UI_ROW_PAD;
        if (value[0]) {   // the label within its column
            float w = ui_text_width(l, label, &lab) + 24, col = UI_ROW_PAD + (w > 240 - UI_ROW_PAD ? w : 240 - UI_ROW_PAD);
            ui_clip(l, (UiRect){r.x, r.y, col - 8, r.h});
            ui_text(l, x, ui_baseline_centred(r.y + r.h * 0.5f, &lab), label, &lab), x = r.x + col;
        }
        ui_clip(l, (UiRect){x, r.y, r.x + r.w - x, r.h});
        ui_text(l, x, ui_baseline_centred(r.y + r.h * 0.5f, &val), value[0] ? value : label, &val);
        return;
    }
    UiRect v = row_frame(l, m, r, i, focus);
    ui_clip(l, (UiRect){r.x, r.y, v.x - r.x - 8, r.h});
    row_name(l, r, label, ui_hd_changed(idx), 0, focus);
    ui_clip(l, v);
    if (arrows) value_arrows(l, m, v, i, value, focus);
    else value_link(l, v, value);
}

static void list(UiList *l, UiMenu *m, const Layout *L) {
    float scroll = place(l, m, L), top = L->body_top - scroll;
    UiRect box = {L->list_x, L->body_top, L->list_w, m->list_view_h};
    ui_clip(l, box);
    notice(l, m, L, top, 1);
    int focus = m->level[m->depth - 1].focus;
    for (int i = 0; i < m->nitems; i++) {
        UiRect r = {L->list_x, top + m->item_y[i], L->list_w - 8, m->item_h[i]};
        if (r.y + r.h < box.y || r.y > box.y + box.h) continue;
        ui_clip(l, box);
        switch (m->items[i].kind) {
        case UI_IT_ORDER_HEAD:
            title_line(l, L, i == 0, r.y, ui_str(m->items[i].index ? "ui.applies.restart" : "ui.order.title"));
            break;
        case UI_IT_SEAT: seat_row(l, m, r, i, i == focus); break;
        case UI_IT_SECTION: section(l, m, L, i, r.y); break;
        case UI_IT_ROW: row(l, m, r, i, i == focus); break;
        case UI_IT_BUTTON:
        case UI_IT_KEY: key_row(l, m, r, i, i == focus); break;
        case UI_IT_AMIIBO: amiibo_row(l, m, r, i, i == focus); break;
        case UI_IT_HD: hd_row(l, m, r, i, i == focus); break;
        case UI_IT_HD_HEAD: hd_head(l, m, L, i, r.y); break;
        default: fact_row(l, m, r, i); break;
        }
    }
    ui_clip_none(l);
    if (m->list_full_h > m->list_view_h) {   // the scroll bar
        UiRect sb = {L->list_x + L->list_w - UI_SCROLL_W, L->body_top, UI_SCROLL_W, m->list_view_h};
        ui_rect(l, sb, UI_C_SCROLL);
        float k = m->list_view_h / m->list_full_h;
        ui_rect(l, (UiRect){sb.x, sb.y + sb.h * scroll / m->list_full_h, sb.w, sb.h * k}, UI_C_SCROLL_THUMB);
    }
}

// ---- the detail pane: the focused item's name, help and facts
typedef struct {
    const char *label;
    char value[300];
    int amber;
} Fact;

// The detail pane's room left under its text, above its facts (ui_view_detail_room): what the last draw left.
static float s_text_bottom, s_room;

static void facts(UiList *l, const Layout *L, const Fact *f, int n) {
    static const char *const LABELS[] = {"ui.fact.chosen", "ui.fact.default", "ui.fact.applies",
                                         "ui.fact.from",   "ui.fact.keys",    "ui.fact.held"};
    float h = UI_FACT_PAD * 2 + 19, y = L->body_bottom - h * (float)n;
    s_room = y - s_text_bottom;
    UiStyle lab = style(UI_FACT_LABEL_SIZE, UI_EXTRABOLD, UI_FACT_LABEL_TRACK, 1, UI_C_FAINT);
    UiStyle val = style(UI_FACT_SIZE, UI_REGULAR, 0, 0, UI_C_TEXT);
    float col = label_column(l, LABELS, (int)(sizeof LABELS / sizeof *LABELS), &lab, UI_FACT_LABEL_W);
    ui_rect(l, (UiRect){L->detail_x, y, L->detail_w, 1}, UI_C_LINE);
    for (int i = 0; i < n; i++, y += h) {
        float cy = y + h * 0.5f;
        ui_clip(l, (UiRect){L->detail_x, y, col - 8, h});   // the label within its column
        ui_text(l, L->detail_x, ui_baseline_centred(cy + 1, &lab), f[i].label, &lab);
        val.rgba = f[i].amber ? UI_C_AMBER : UI_C_TEXT;
        ui_clip(l, (UiRect){L->detail_x + col, y, L->detail_w - col, h});
        ui_text(l, L->detail_x + col, ui_baseline_centred(cy, &val), f[i].value, &val);
        ui_clip_none(l);
        ui_rect(l, (UiRect){L->detail_x, y + h, L->detail_w, 1}, UI_C_LINE);
    }
}

static float detail_text(UiList *l, const Layout *L, const char *title, const char *help, const char *more) {
    UiStyle h2 = style(UI_H2_SIZE, UI_EXTRABOLD, UI_H2_TRACK, 1, UI_C_TEXT);
    UiStyle p = style(UI_P_SIZE, UI_REGULAR, 0, 0, UI_C_PARA);
    float y = L->body_top;
    ui_clip(l, (UiRect){L->detail_x, y, L->detail_w, L->body_bottom - y});
    // the title wraps: a long name in a large menu in a small window is wider than the pane (ui-menu-fit)
    y += (float)ui_text_wrap(l, L->detail_x, y, L->detail_w, 28, 0, title, &h2, 1) * 28 + UI_DETAIL_GAP;
    y += (float)ui_text_wrap(l, L->detail_x, y, L->detail_w, UI_P_LINE, 0, help, &p, 1) * UI_P_LINE;
    if (more && more[0]) {
        p.rgba = UI_C_DIM;
        y += UI_DETAIL_GAP;
        y += (float)ui_text_wrap(l, L->detail_x, y, L->detail_w, UI_P_LINE, 0, more, &p, 1) * UI_P_LINE;
    }
    ui_clip_none(l);
    s_text_bottom = y, s_room = L->body_bottom - y;
    return y;
}

float ui_view_detail_room(void) {
    return s_room;
}

static void row_detail(UiList *l, UiMenu *m, const Layout *L, int row) {
    const CfgRow *r = &cfg_store_table(m->store)->rows[row];
    CfgRowState st;
    cfg_menu_row_state(m->store, row, &st);
    char more[1600];
    ui_menu_value_help(m, row, more, sizeof more);
    detail_text(l, L, ui_str(r->label), ui_str(r->help), more);
    if (r->option < 0 && !r->preset) return;
    Fact f[4];
    int n = 0;
    f[n].label = ui_str("ui.fact.chosen"), f[n].amber = 0;
    ui_menu_value_text(m, row, f[n++].value, sizeof f[0].value);
    f[n].label = ui_str("ui.fact.default"), f[n].amber = 0;
    ui_menu_default_text(m, row, f[n++].value, sizeof f[0].value);
    f[n].label = ui_str("ui.fact.applies"), f[n].amber = r->applies == CFG_APPLIES_RESTART;
    snprintf(f[n++].value, sizeof f[0].value, "%s",
             ui_str(r->applies == CFG_APPLIES_RESTART ? "ui.applies.restart" : "ui.applies.live"));
    if (st.from[0] && strncmp(st.from, "default", 7) && strncmp(st.from, "settings.toml", 13) &&
        strncmp(st.from, "menu", 4)) {   // a preset has none: its rows say where theirs came from
        f[n].label = ui_str("ui.fact.from"), f[n].amber = 1;
        snprintf(f[n++].value, sizeof f[0].value, "%s", st.from);
    }
    facts(l, L, f, n);
}

static void detail(UiList *l, UiMenu *m, const Layout *L) {
    int i = m->level[m->depth - 1].focus;
    s_text_bottom = L->body_top, s_room = L->body_bottom - L->body_top;
    if (ui_menu_page_kind(m) == UI_PAGE_ABOUT) {
        detail_text(l, L, ui_str("ui.about.title"), ui_str("ui.about.help"), NULL);
        return;
    }
    if (i < 0 || i >= m->nitems) return;
    UiItem it = m->items[i];
    if (it.kind == UI_IT_SEAT) {
        char label[96], num[8];
        snprintf(num, sizeof num, "%d", m->moving ? m->moving : it.index + 1);
        ui_strf(label, sizeof label, "ui.applet.player", "n", num, NULL);
        const InputSeat *seat = &m->seats.seat[it.index];
        const char *help = ui_str(m->moving ? "ui.order.to" : "ui.order.help");
        detail_text(l, L, label, help, seat->occupied && !seat->movable ? ui_str("ui.order.unavailable") : NULL);
    } else if (it.kind == UI_IT_ROW) {
        row_detail(l, m, L, it.index);
    } else if (it.kind == UI_IT_KEY) {
        char label[96], keys[128];
        snprintf(label, sizeof label, "ui.target.%s", pad_map_target_name(it.index));
        ui_menu_key_names(m, it.index, keys, sizeof keys);
        detail_text(l, L, ui_str(label), ui_str("ui.keys.help"), NULL);
        Fact f[2] = {{ui_str("ui.fact.keys"), "", 0}, {ui_str("ui.fact.applies"), "", 1}};
        snprintf(f[0].value, sizeof f[0].value, "%s", keys);
        snprintf(f[1].value, sizeof f[1].value, "%s", ui_str("ui.applies.restart"));
        facts(l, L, f, 2);
    } else if (it.kind == UI_IT_BUTTON) {
        char label[96];
        snprintf(label, sizeof label, "ui.target.%s", pad_map_target_name(it.index));
        detail_text(l, L, ui_str(label), ui_str("ui.pad-buttons.help"), NULL);
        Fact f[1] = {{ui_str("ui.fact.applies"), "", 0}};
        snprintf(f[0].value, sizeof f[0].value, "%s", ui_str("ui.applies.live"));
        facts(l, L, f, 1);
    } else if (it.kind == UI_IT_AMIIBO) {
        detail_text(l, L, ui_str(it.index < 0 ? "ui.amiibo.remove" : "ui.amiibo.hold"), ui_str("ui.amiibo.help"),
                    NULL);
        const char *held = ui_menu_amiibo_held(m);
        Fact f[1] = {{ui_str("ui.fact.held"), "", 0}};
        snprintf(f[0].value, sizeof f[0].value, "%s", held ? held : ui_str("ui.amiibo.nothing"));
        facts(l, L, f, 1);
    } else if (it.kind == UI_IT_HD) {
        char title[160], help[512], more[256];
        ui_hd_help(m, it.index, title, sizeof title, help, sizeof help, more, sizeof more);
        detail_text(l, L, title, help, more);
        Fact f[1] = {{ui_str("ui.fact.applies"), "", 0}};
        snprintf(f[0].value, sizeof f[0].value, "%s", ui_str("ui.applies.live"));
        if (it.index >= 0) facts(l, L, f, 1);
    }
}

// ---- the footer: the button prompts, and the restart count or the latest note at the right
static float prompt(UiList *l, float x, float cy, int button, const char *label, const UiViewOptions *o) {
    static const char *const KEYS[4] = {"ENTER", "ESCAPE", "BACKSPACE", "R"};
    static const uint32_t CP[4] = {0xE0E0, 0xE0E1, 0xE0E2, 0xE0E3};
    int kb = o->family && !strcmp(o->family, "keyboard");
    float w = kb ? ui_icon(l, x + 14, cy, 0, NULL, 0, KEYS[button], 30, UI_C_KEY_BG)
                 : ui_icon(l, x + UI_KEY * 0.5f, cy, CP[button], o->family, o->position, NULL, 30, UI_C_KEY_BG);
    if (w <= 0) w = UI_KEY;
    x += (kb ? w : UI_KEY) + UI_KEY_GAP;
    UiStyle st = style(UI_FOOT_SIZE, UI_BOLD, UI_FOOT_TRACK, 1, UI_C_DIM);
    return x + ui_text(l, x, ui_baseline_centred(cy, &st), label, &st) + UI_FOOT_GAP;
}

static void footer(UiList *l, UiMenu *m, const Layout *L, const UiViewOptions *o) {
    ui_rect(l, (UiRect){L->x0, L->foot_y, L->x1 - L->x0, 1}, UI_C_LINE);
    float cy = L->foot_y + UI_FOOT_TOP + UI_KEY * 0.5f, x = L->x0;
    UiPageKind k = ui_menu_page_kind(m);
    x = prompt(l, x, cy, 0, ui_str("ui.prompt.select"), o);
    x = prompt(l, x, cy, 1, ui_str(m->depth > 1 ? "ui.prompt.back" : "ui.prompt.close"), o);
    int focus = m->level[m->depth - 1].focus;
    if ((k == UI_PAGE_TABLE || k == UI_PAGE_KEYS || k == UI_PAGE_BUTTONS) && focus >= 0 && m->items[focus].kind != UI_IT_SEAT)
        x = prompt(l, x, cy, 2, ui_str("ui.prompt.default"), o);
    if (k == UI_PAGE_TABLE && m->depth == 1) x = prompt(l, x, cy, 3, ui_str("ui.prompt.restore"), o);
    UiStyle st = style(UI_FOOT_SIZE, UI_BOLD, UI_FOOT_TRACK, 1, UI_C_AMBER);
    char text[300], num[16];
    int n = ui_menu_restart_count(m);
    snprintf(num, sizeof num, "%d", n);
    if (m->note[0]) snprintf(text, sizeof text, "%s", m->note);
    else if (n) ui_strf(text, sizeof text, n == 1 ? "ui.restart.one" : "ui.restart.many", "n", num, NULL);
    else return;
    float w = ui_text_width(l, text, &st);
    ui_clip(l, (UiRect){x + 8, L->foot_y, L->x1 - x - 6, UI_FOOT_TOP * 2 + UI_KEY});   // never over the prompts
    ui_text(l, L->x1 - w, ui_baseline_centred(cy, &st), text, &st);
    if (!m->note[0]) ui_circle(l, L->x1 - w - 16, cy, 3, UI_C_AMBER);
    ui_clip_none(l);
}

// ---- the question dialogs
static void dialog(UiList *l, UiMenu *m, const Layout *L) {
    ui_rect(l, L->s, UI_RGBA(0, 0, 0, 128));
    float w = 760, x = L->s.x + (L->s.w - w) * 0.5f;
    char target[96];
    const char *title, *body, *ans[2] = {NULL, NULL};   // the texts themselves: a translation has no length limit
    if (m->dialog == UI_DLG_RESTORE) {
        title = ui_str("ui.dialog.restore.title"), body = ui_str("ui.dialog.restore.body");
        ans[0] = ui_str("ui.dialog.restore.yes"), ans[1] = ui_str("ui.dialog.cancel");
    } else if (m->dialog == UI_DLG_RESTART) {
        title = ui_str("ui.dialog.restart.title"), body = ui_str("ui.dialog.restart.body");   // the footer counts them
        ans[0] = ui_str("ui.dialog.restart.now"), ans[1] = ui_str("ui.dialog.restart.later");
    } else {
        snprintf(target, sizeof target, "ui.target.%s", pad_map_target_name(m->capture));
        title = ui_str(target), body = ui_str(m->dialog == UI_DLG_KEY ? "ui.dialog.key.body" : "ui.dialog.button.body");
    }
    UiStyle h2 = style(UI_H2_SIZE, UI_EXTRABOLD, UI_H2_TRACK, 1, UI_C_TEXT);
    UiStyle p = style(UI_P_SIZE, UI_REGULAR, 0, 0, UI_C_PARA);
    int lines = ui_text_wrap(l, x + 40, 0, w - 80, UI_P_LINE, 0, body, &p, 0);
    float h = 40 + 28 + 18 + (float)lines * UI_P_LINE + (ans[0] ? 30 + UI_ROW_H * 2 : 0) + 40;
    float y = L->s.y + (L->s.h - h) * 0.5f;
    ui_glow(l, (UiRect){x, y, w, h}, 40, UI_RGBA(0, 0, 0, 160));
    ui_rect(l, (UiRect){x, y, w, h}, UI_C_DIALOG);
    ui_rect(l, (UiRect){x, y, w, 3}, UI_C_FLAME2);
    ui_text(l, x + 40, ui_baseline_centred(y + 54, &h2), title, &h2);
    ui_text_wrap(l, x + 40, y + 86, w - 80, UI_P_LINE, 0, body, &p, 1);
    float by = y + 86 + (float)lines * UI_P_LINE + 30;
    for (int a = 0; a < 2 && ans[a]; a++, by += UI_ROW_H) {
        UiRect r = {x + 40, by, w - 80, UI_ROW_H};
        if (a == m->answer) {
            ui_rect_hgrad(l, r, UI_C_FOCUS0, UI_C_FOCUS1);
            ui_rect(l, (UiRect){r.x, r.y, UI_FOCUS_BAR, r.h}, UI_C_BALL);
        }
        UiStyle st = style(UI_ROW_SIZE, a == m->answer ? UI_SEMIBOLD : UI_REGULAR, 0, 0, UI_C_TEXT);
        ui_text(l, r.x + UI_ROW_PAD, ui_baseline_centred(r.y + r.h * 0.5f, &st), ans[a], &st);
        hit(m, r, UI_HIT_ANSWER, a);
    }
}

void ui_view_draw(UiList *l, UiMenu *m, const UiViewOptions *o) {
    Layout L = layout(l);
    m->nhits = 0;
    shade(l, &L);
    header(l, m, &L, o);
    tabs(l, m, &L, o);
    list(l, m, &L);
    ui_round_rect(l, (UiRect){L.detail_x - 20, L.body_top - 12, L.detail_w + 40,
                              L.body_bottom - L.body_top + 24}, 12, UI_RGBA(88, 111, 144, 29));
    detail(l, m, &L);
    footer(l, m, &L, o);
    if (m->dialog) {
        m->nhits = 0;   // the dialog takes the mouse
        dialog(l, m, &L);
    }
    ui_clip_none(l);
}
