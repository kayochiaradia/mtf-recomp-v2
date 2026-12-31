// The rows of the page's list: each kind of setting with its control (a choice between arrows, a slider, a check box,
// a link), and the rows of the pages the menu fills itself (the players' seats, keys and buttons, amiibo, HD rumble,
// the facts of About). A name or a value that does not fit is cut with an ellipsis; the help card shows it whole.
// doc: docs/dev/reference/ui.md#the-view
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "input/pad_map.h"
#include "ui_hd.h"
#include "ui_strings.h"
#include "ui_theme.h"
#include "ui_view_parts.h"

static UiStyle body(const UiView *v, UiWeight w, uint32_t rgba) { return ui_v_style(UI_BODY_SIZE * v->k, w, rgba); }

UiRect ui_v_control(const UiView *v, UiRect r) {
    float w = fmaxf(r.w * UI_CONTROL_SHARE, UI_CONTROL_MIN);
    (void)v;
    return (UiRect){r.x + r.w - w, r.y, w, r.h};
}

// The row's plate and name; the name ends before `end`.
static void plate(UiView *v, UiRect r, int focus) {
    ui_round_rect(v->l, r, UI_R_ROW, UI_C_SUNKEN);
    ui_v_outline(v, r, focus);
}

static void name(UiView *v, UiRect r, float end, const char *text) {
    UiStyle st = body(v, UI_REGULAR, UI_C_INK);
    ui_text_fit(v->l, r.x + 12, ui_baseline_centred(r.y + r.h * 0.5f, &st), end - r.x - 12, text, &st, UI_LEFT);
}

// A value between x and x + w; whether the focused row's was cut is noted for the help card.
static void value(UiView *v, float x, float w, float cy, const char *text, const UiStyle *st, UiAlign align, int focus) {
    ui_text_fit(v->l, x, ui_baseline_centred(cy, st), w, text, st, align);
    if (focus && ui_text_width(v->l, text, st) > w) v->cut = 1;
}

static void choice(UiView *v, UiRect c, int i, const char *text, int focus) {
    UiStyle st = body(v, UI_REGULAR, UI_C_INK);
    float cy = c.y + c.h * 0.5f;
    ui_v_arrow(v->l, c.x + UI_STEP_W * 0.5f, cy, 24, 1, UI_C_SAND);
    ui_v_arrow(v->l, c.x + c.w - UI_STEP_W * 0.5f, cy, 24, 3, UI_C_SAND);
    value(v, c.x + UI_STEP_TEXT, c.w - 2 * UI_STEP_TEXT, cy, text, &st, UI_CENTRE, focus);
    ui_v_hit(v, (UiRect){c.x, c.y, UI_STEP_W, c.h}, UI_HIT_LEFT, i);
    ui_v_hit(v, (UiRect){c.x + c.w - UI_STEP_W, c.y, UI_STEP_W, c.h}, UI_HIT_RIGHT, i);
}

static void slider(UiView *v, UiRect c, int i, float at, const char *text, int focus) {
    UiStyle st = body(v, UI_REGULAR, UI_C_INK);
    float cy = c.y + c.h * 0.5f, vw = fminf(fmaxf(ui_text_width(v->l, text, &st), 104), c.w * 0.42f);
    float x = c.x + UI_SLIDER_IN, w = c.w - 2 * UI_SLIDER_IN - vw - 16;
    at = fminf(fmaxf(at, 0), 1);
    ui_round_rect(v->l, (UiRect){x, cy - 6, w, 12}, 6, UI_C_BORDER);
    if (at > 0) ui_round_rect(v->l, (UiRect){x, cy - 6, fmaxf(w * at, 12), 12}, 6, UI_C_ACCENT);
    ui_circle(v->l, x + w * at, cy, 13, UI_C_ACCENT);
    value(v, c.x + c.w - UI_SLIDER_IN - vw, vw, cy, text, &st, UI_RIGHT, focus);
    ui_v_hit(v, (UiRect){x, c.y, w, c.h}, UI_HIT_SLIDER, i);
}

static void check_box(UiView *v, UiRect r, int on) {
    UiRect b = {r.x + r.w - 12 - UI_CHECK, r.y + (r.h - UI_CHECK) * 0.5f, UI_CHECK, UI_CHECK};
    if (on) ui_round_rect(v->l, b, UI_R_SMALL, UI_C_GOOD);
    ui_round_border(v->l, b, UI_R_SMALL, 2, on ? UI_C_GOOD : UI_C_MUTED);
    if (on) ui_v_check(v->l, b.x + UI_CHECK * 0.5f, b.y + UI_CHECK * 0.5f, UI_CHECK, UI_C_ACCENT_INK);
}

// What the row holds, at the right: a link's value before its arrow, a key's name.
static void held(UiView *v, UiRect c, const char *text, uint32_t rgba, int arrow, int focus) {
    UiStyle st = body(v, UI_REGULAR, rgba);
    float cy = c.y + c.h * 0.5f, end = c.x + c.w - (arrow ? 42 : 18);
    if (arrow) ui_v_arrow(v->l, c.x + c.w - 24, cy, 24, 3, UI_C_MUTED);
    if (text[0]) value(v, c.x, end - c.x, cy, text, &st, UI_RIGHT, focus);
}

// Where the name ends in a row that only holds a text: before that text, which has its control's place, or less.
static float name_end(UiView *v, UiRect c, const char *text, int arrow) {
    UiStyle st = body(v, UI_REGULAR, UI_C_INK);
    float right = c.x + c.w - (arrow ? 42 : 18);
    return text[0] ? right - fminf(ui_text_width(v->l, text, &st), right - c.x) - 16 : c.x + c.w - (arrow ? 48 : 12);
}

// ---- a row of the table
static void table_row(UiView *v, UiRect r, int i, int focus) {
    UiMenu *m = v->m;
    int row = m->items[i].index;
    const CfgRow *cr = &cfg_store_table(m->store)->rows[row];
    CfgRowState st;
    cfg_menu_row_state(m->store, row, &st);
    UiRect c = ui_v_control(v, r);
    if (cr->flags & CFG_ROW_UNDER) r.x += UI_UNDER_INDENT, r.w -= UI_UNDER_INDENT;   // a row a preset sets: under it
    plate(v, r, focus);
    ui_v_hit(v, r, UI_HIT_ITEM, i);
    char text[256];
    ui_menu_value_text(m, row, text, sizeof text);
    int toggle = cr->kind == CFG_KIND_TOGGLE;
    name(v, r, toggle ? r.x + r.w - UI_CHECK - 28 : cr->kind == CFG_KIND_LINK ? name_end(v, c, text, 1) : c.x - 16,
         ui_str(cr->label));
    if (toggle) check_box(v, r, strcmp(st.value, "0") != 0);
    else if (cr->kind == CFG_KIND_LINK) held(v, c, text, UI_C_MUTED, 1, focus);
    else if (cr->kind == CFG_KIND_SLIDER) {
        long long x = cr->lo;
        sscanf(st.value, "%lld", &x);
        slider(v, c, i, cr->hi > cr->lo ? (float)(x - cr->lo) / (float)(cr->hi - cr->lo) : 0, text, focus);
    } else choice(v, c, i, text, focus);
}

// ---- the pages the menu fills itself
// A row of the keyboard's keys or of a gamepad's buttons: the game's button, and what presses it.
static void key_row(UiView *v, UiRect r, int i, int focus) {
    UiMenu *m = v->m;
    char label[96], keys[128];
    snprintf(label, sizeof label, "ui.target.%s", pad_map_target_name(m->items[i].index));
    if (m->items[i].kind == UI_IT_BUTTON) ui_menu_button_name(m, m->items[i].index, keys, sizeof keys);
    else ui_menu_key_names(m, m->items[i].index, keys, sizeof keys);
    UiRect c = ui_v_control(v, r);
    plate(v, r, focus);
    ui_v_hit(v, r, UI_HIT_ITEM, i);
    name(v, r, name_end(v, c, keys, 0), ui_str(label));
    held(v, c, keys, UI_C_INK, 0, focus);
}

static void amiibo_row(UiView *v, UiRect r, int i, int focus) {
    UiMenu *m = v->m;
    char model[96] = "";
    int k = m->items[i].index;
    const char *label = k < 0 ? ui_str("ui.amiibo.remove") : ui_menu_amiibo(m, k, model, sizeof model);
    const char *now = ui_menu_amiibo_held(m);
    int on = k >= 0 && now && label && !strcmp(now, label);
    UiRect c = ui_v_control(v, r);
    plate(v, r, focus);
    ui_v_hit(v, r, UI_HIT_ITEM, i);
    if (on) ui_v_check(v->l, c.x + c.w - 28, r.y + r.h * 0.5f, 28, UI_C_GOOD), c.w -= 32;
    const char *text = k < 0 ? (now ? now : ui_str("ui.amiibo.nothing")) : model;
    name(v, r, name_end(v, c, text, 0), label ? label : "");
    held(v, c, text, UI_C_MUTED, 0, focus);
}

// A fact: its label in a third of the row, its text beside it on as many lines as it needs.
static void fact(UiView *v, UiRect r, const char *label, const char *text) {
    UiStyle lab = ui_v_style(UI_HELP_SIZE * v->k, UI_REGULAR, UI_C_MUTED), val = lab;
    val.rgba = UI_C_INK;
    float line = lab.size * UI_LINE, top = r.y + UI_FACT_PAD, x = r.x + 14, w = r.w - 28;
    ui_round_rect(v->l, r, UI_R_ROW, UI_C_SUNKEN);
    if (label[0] && text[0]) {
        ui_text_wrap(v->l, x, top, w * UI_FACT_SHARE - 12, line, 0, label, &lab, 1);
        x += w * UI_FACT_SHARE, w -= w * UI_FACT_SHARE;
    }
    ui_text_wrap(v->l, x, top, w, line, 0, text[0] ? text : label, &val, 1);
}

static float fact_height(UiView *v, const char *label, const char *text) {
    UiStyle st = ui_v_style(UI_HELP_SIZE * v->k, UI_REGULAR, UI_C_INK);
    float w = v->f.rows.w - 2 * UI_ROWS_IN - 28, line = st.size * UI_LINE, left = w * UI_FACT_SHARE;
    int two = label[0] && text[0];
    int a = two ? ui_text_wrap(v->l, 0, 0, left - 12, line, 0, label, &st, 0) : 0;
    int b = ui_text_wrap(v->l, 0, 0, two ? w - left : w, line, 0, text[0] ? text : label, &st, 0);
    return fmaxf((float)(a > b ? a : b) * line + 2 * UI_FACT_PAD, UI_ROW_MIN);
}

// The label and the text of a fact item (About's, HD rumble's status and credit); 0 for any other.
static int fact_texts(UiMenu *m, UiItem it, char *label, size_t lcap, char *text, size_t tcap) {
    static const char *const KEYS[UI_FACTS] = {"ui.about.version", "ui.about.gpu", "ui.about.driver",
                                               "ui.about.data", "ui.about.settings", "ui.about.licences-label"};
    if (it.kind == UI_IT_HD && !ui_hd_focusable(it.index)) {
        ui_hd_texts(m, it.index, label, lcap, text, tcap);
        return 1;
    }
    if (it.kind != UI_IT_FACT) return 0;
    snprintf(label, lcap, "%s", ui_str(KEYS[it.index]));
    ui_menu_fact(m, (UiFact)it.index, text, tcap);
    return 1;
}

static void hd_row(UiView *v, UiRect r, int i, int focus) {
    char label[160], text[256];
    int idx = v->m->items[i].index, on = 0;
    float at = 0;
    ui_hd_texts(v->m, idx, label, sizeof label, text, sizeof text);
    UiHdControl kind = ui_hd_control(v->m, idx, &on, &at);
    UiRect c = ui_v_control(v, r);
    plate(v, r, focus);
    ui_v_hit(v, r, UI_HIT_ITEM, i);
    name(v, r, kind == UI_HD_CHECK ? r.x + r.w - UI_CHECK - 28 : kind == UI_HD_ACTION ? name_end(v, c, text, 0) : c.x - 16, label);
    if (kind == UI_HD_CHECK) check_box(v, r, on);
    else if (kind == UI_HD_SLIDER) slider(v, c, i, at, text, focus);
    else if (kind == UI_HD_CHOICE) choice(v, c, i, text, focus);
    else held(v, c, text, UI_C_MUTED, 0, focus);
}

// doc: docs/dev/reference/ui.md#session-order
static void seat_row(UiView *v, UiRect r, int i, int focus) {
    static const uint32_t COLOR[INPUT_PLAYERS] = {UI_HEX(0xff8862, 255), UI_HEX(0x70caff, 255), UI_HEX(0xffd065, 255),
                                                  UI_HEX(0x89e6b2, 255)};
    const UiMenu *m = v->m;
    int seat = m->items[i].index, moving = m->moving == seat + 1;
    const InputSeat *s = &m->seats.seat[seat];
    uint32_t color = s->occupied ? COLOR[seat] : UI_C_MUTED;
    float cy = r.y + r.h * 0.5f, x = r.x + 38;
    plate(v, r, focus);
    if (moving) ui_round_rect(v->l, r, UI_R_ROW, UI_C_HOVER);
    ui_v_hit(v, r, UI_HIT_ITEM, i);
    char number[8], label[90];
    snprintf(number, sizeof number, "%d", seat + 1);
    ui_strf(label, sizeof label, "ui.applet.player", "n", number, NULL);
    if (s->pressed) ui_circle(v->l, x, cy, 24, UI_C_INK);
    ui_circle(v->l, x, cy, 19, color);
    UiStyle num = ui_v_style(22, UI_BOLD, UI_C_ACCENT_INK), who = body(v, UI_BOLD, color);
    ui_text_fit(v->l, x - 19, ui_baseline_centred(cy, &num), 38, number, &num, UI_CENTRE);
    ui_text_fit(v->l, r.x + 74, ui_baseline_centred(cy, &who), r.w * UI_SEAT_SHARE - 74 - 12, label, &who, UI_LEFT);
    UiRect c = {r.x + r.w * UI_SEAT_SHARE, r.y, r.w * (1 - UI_SEAT_SHARE), r.h};
    if (moving) ui_v_check(v->l, c.x + c.w - 28, cy, 28, UI_C_ACCENT), c.w -= 32;
    held(v, c, s->occupied ? s->name : ui_str("player.choice.none"), s->occupied ? UI_C_INK : UI_C_MUTED,
         s->movable && !moving, focus);
}

float ui_v_row_height(UiView *v, int i) {
    char label[160], text[600];
    if (v->m->items[i].kind == UI_IT_SEAT) return UI_SEAT_H;
    return fact_texts(v->m, v->m->items[i], label, sizeof label, text, sizeof text) ? fact_height(v, label, text)
                                                                                    : UI_ROW_MIN;
}

void ui_v_row(UiView *v, int i, float y, int focus) {
    UiRect r = {v->f.rows.x + UI_ROWS_IN, y, v->f.rows.w - 2 * UI_ROWS_IN, v->m->item_h[i]};
    char label[160], text[600];
    if (fact_texts(v->m, v->m->items[i], label, sizeof label, text, sizeof text)) {
        fact(v, r, label, text);
        return;
    }
    switch (v->m->items[i].kind) {
    case UI_IT_SEAT: seat_row(v, r, i, focus); break;
    case UI_IT_BUTTON:
    case UI_IT_KEY: key_row(v, r, i, focus); break;
    case UI_IT_AMIIBO: amiibo_row(v, r, i, focus); break;
    case UI_IT_HD: hd_row(v, r, i, focus); break;
    default: table_row(v, r, i, focus); break;
    }
}
