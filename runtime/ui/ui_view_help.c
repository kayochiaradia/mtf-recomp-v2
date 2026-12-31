// The help card beside the page's card, its bottom level with it: the focused item's name, its help, its value's own
// help, its default and what a change of it waits for; and the questions, a page of the card in place of the list.
// doc: docs/dev/reference/ui.md#the-view
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "input/pad_map.h"
#include "ui_hd.h"
#include "ui_strings.h"
#include "ui_theme.h"
#include "ui_view_parts.h"

typedef enum { P_NAME, P_HELP, P_VALUE, P_WARN } Look;   // the title, a paragraph, one behind an accent or a warning bar

typedef struct {
    Look look[8];
    char text[8][1700];
    int n;
} Help;

static float s_room;   // the last draw's room left over the texts (ui_view_help_room)

float ui_view_help_room(void) { return s_room; }

static char *add(Help *h, Look look) {
    static char spare[1700];
    if (h->n >= (int)(sizeof h->look / sizeof *h->look)) return spare;
    h->look[h->n] = look;
    h->text[h->n][0] = 0;
    return h->text[h->n++];
}

static void say(Help *h, Look look, const char *text) {
    if (text && text[0]) snprintf(add(h, look), sizeof h->text[0], "%s", text);
}

// ---- what the focused item says
static void row_help(UiView *v, Help *h, int row) {
    UiMenu *m = v->m;
    const CfgRow *r = &cfg_store_table(m->store)->rows[row];
    CfgRowState st;
    char text[256], value[1600];
    cfg_menu_row_state(m->store, row, &st);
    say(h, P_NAME, ui_str(r->label));
    say(h, P_HELP, ui_str(r->help));
    ui_menu_value_help(m, row, value, sizeof value);
    if (v->cut) {   // the row has no room for the value: here it is whole
        ui_menu_value_text(m, row, text, sizeof text);
        snprintf(add(h, P_VALUE), sizeof h->text[0], "%s%s%s", text, value[0] ? "\n" : "", value);
    } else say(h, P_VALUE, value);
    if (r->option < 0 && !r->preset) return;
    ui_menu_default_text(m, row, text, sizeof text);
    if (text[0]) ui_strf(add(h, P_HELP), sizeof h->text[0], "ui.help.default", "value", text, NULL);
    if (st.from[0] && strncmp(st.from, "default", 7) && strncmp(st.from, "settings.toml", 13) &&
        strncmp(st.from, "menu", 4))   // a preset has none: its rows say where theirs came from
        ui_strf(add(h, P_WARN), sizeof h->text[0], "ui.help.from", "source", st.from, NULL);
    if (r->applies == CFG_APPLIES_RESTART) say(h, P_WARN, ui_str("ui.help.restart"));
}

static void seat_help(UiView *v, Help *h, int index) {
    const UiMenu *m = v->m;
    const InputSeat *seat = &m->seats.seat[index];
    char num[8], text[96];
    snprintf(num, sizeof num, "%d", m->moving ? m->moving : index + 1);
    say(h, P_NAME, ui_strf(text, sizeof text, "ui.applet.player", "n", num, NULL));
    say(h, P_HELP, ui_str(m->moving ? "ui.order.to" : "ui.order.help"));
    if (v->cut) say(h, P_VALUE, seat->name);
    if (seat->occupied && !seat->movable) say(h, P_WARN, ui_str("ui.order.unavailable"));
}

static void hd_help(UiView *v, Help *h, int index) {
    char title[160], help[512], more[256], value[256];
    ui_hd_help(v->m, index, title, sizeof title, help, sizeof help, more, sizeof more);
    say(h, P_NAME, title);
    say(h, P_HELP, help);
    if (v->cut) ui_hd_texts(v->m, index, title, sizeof title, value, sizeof value), say(h, P_VALUE, value);
    say(h, P_WARN, more);
}

// The name and the help of the item with the focus.
static void item_help(UiView *v, Help *h) {
    UiMenu *m = v->m;
    int i = m->level[m->depth - 1].focus;
    char key[96], text[128];
    if (ui_menu_page_kind(m) == UI_PAGE_ABOUT) {
        say(h, P_NAME, ui_str("ui.about.title")), say(h, P_HELP, ui_str("ui.about.help"));
        return;
    }
    if (i < 0 || i >= m->nitems) return;
    UiItem it = m->items[i];
    switch (it.kind) {
    case UI_IT_SEAT: seat_help(v, h, it.index); break;
    case UI_IT_ROW: row_help(v, h, it.index); break;
    case UI_IT_HD: hd_help(v, h, it.index); break;
    case UI_IT_KEY:
    case UI_IT_BUTTON:
        snprintf(key, sizeof key, "ui.target.%s", pad_map_target_name(it.index));
        say(h, P_NAME, ui_str(key));
        say(h, P_HELP, ui_str(it.kind == UI_IT_KEY ? "ui.keys.help" : "ui.pad-buttons.help"));
        if (v->cut) {
            if (it.kind == UI_IT_KEY) ui_menu_key_names(m, it.index, text, sizeof text);
            else ui_menu_button_name(m, it.index, text, sizeof text);
            say(h, P_VALUE, text);
        }
        if (it.kind == UI_IT_KEY) say(h, P_WARN, ui_str("ui.help.restart"));
        break;
    case UI_IT_AMIIBO: {
        const char *held = ui_menu_amiibo_held(m), *name = NULL;
        if (it.index >= 0) name = ui_menu_amiibo(m, it.index, text, sizeof text);
        say(h, P_NAME, name ? name : ui_str("ui.amiibo.remove"));
        say(h, P_HELP, ui_str("ui.amiibo.help"));
        ui_strf(add(h, P_VALUE), sizeof h->text[0], "ui.help.reader", "name", held ? held : ui_str("ui.amiibo.nothing"),
                NULL);
        break;
    }
    default: break;
    }
}

// ---- the paragraphs one under the other from (x, y): their height
static float paragraphs(UiView *v, const Help *h, float x, float y, float w, int draw) {
    float top = y;
    for (int i = 0; i < h->n; i++) {
        static const uint32_t INK[] = {UI_C_INK, UI_C_MUTED, UI_C_INK, UI_C_WARN};
        Look k = h->look[i];
        UiStyle st = ui_v_style(UI_HELP_SIZE * v->k, k == P_NAME ? UI_BOLD : UI_REGULAR, INK[k]);
        float in = k == P_VALUE || k == P_WARN ? 14 : 0, line = st.size * UI_LINE;
        if (i) y += UI_PARA_GAP;
        float t = line * (float)ui_text_wrap(v->l, x + in, y, w - in, line, 0, h->text[i], &st, draw);
        if (in > 0 && draw) ui_round_rect(v->l, (UiRect){x, y, 2.5f, t}, 1.25f, k == P_WARN ? UI_C_WARN : UI_C_ACCENT);
        y += t;
    }
    return y - top;
}

void ui_v_help(UiView *v) {
    static Help h;   // the menu's thread draws, one list at a time
    h.n = 0;
    say(&h, P_WARN, v->m->note);
    item_help(v, &h);
    UiRect r = v->f.help;
    s_room = r.h;
    if (!h.n) return;
    float w = r.w - 2 * UI_HELP_PAD_X, tall = paragraphs(v, &h, 0, 0, w, 0) + 2 * UI_HELP_PAD_Y;
    s_room = r.h - tall;
    float now = ui_motion(&v->m->help, fminf(tall, r.h), v->o->now_ns);
    UiRect card = {r.x, r.y + r.h - now, r.w, now};
    ui_shadow(v->l, card, UI_R_CARD, 6, 24, UI_C_SHADOW);
    ui_round_rect(v->l, card, UI_R_CARD, UI_C_CARD);
    ui_clip(v->l, card);
    paragraphs(v, &h, r.x + UI_HELP_PAD_X, card.y + UI_HELP_PAD_Y, w, 1);
    ui_clip_none(v->l);
}

// ---- the questions
void ui_v_question(UiView *v) {
    const UiMenu *m = v->m;
    char target[96];
    const char *title, *body, *ans[2] = {NULL, NULL};   // the texts themselves: a translation has no length limit
    if (m->dialog == UI_DLG_RESTORE) {
        title = ui_str("ui.dialog.restore.title"), body = ui_str("ui.dialog.restore.body");
        ans[0] = ui_str("ui.dialog.restore.yes"), ans[1] = ui_str("ui.dialog.cancel");
    } else if (m->dialog == UI_DLG_RESTART) {
        title = ui_str("ui.dialog.restart.title"), body = ui_str("ui.dialog.restart.body");
        ans[0] = ui_str("ui.dialog.restart.now"), ans[1] = ui_str("ui.dialog.restart.later");
    } else {
        snprintf(target, sizeof target, "ui.target.%s", pad_map_target_name(m->capture));
        title = ui_str(target), body = ui_str(m->dialog == UI_DLG_KEY ? "ui.dialog.key.body" : "ui.dialog.button.body");
    }
    float x = v->f.rows.x + UI_ROWS_IN, w = v->f.rows.w - 2 * UI_ROWS_IN, y = v->f.rows.y + UI_ROW_GAP;
    UiStyle head = ui_v_style(UI_HELP_SIZE * v->k, UI_BOLD, UI_C_ACCENT);
    head.tracking = UI_SEC_TRACK;
    float line = head.size * UI_LINE;
    y += line * (float)ui_text_wrap(v->l, x + 12, y + 6, w - 24, line, 0, title, &head, 1) + 6 + 2 * UI_ROW_GAP;
    UiStyle p = ui_v_style(UI_HELP_SIZE * v->k, UI_REGULAR, UI_C_INK);
    y += line * (float)ui_text_wrap(v->l, x + 12, y, w - 24, line, 0, body, &p, 1);
    int n = ui_menu_restart_count(v->m);
    if (m->dialog == UI_DLG_RESTART) {
        char num[16], text[200];
        snprintf(num, sizeof num, "%d", n);
        ui_strf(text, sizeof text, n == 1 ? "ui.restart.one" : "ui.restart.many", "n", num, NULL);
        p.rgba = UI_C_WARN, y += UI_PARA_GAP;
        y += line * (float)ui_text_wrap(v->l, x + 12, y, w - 24, line, 0, text, &p, 1);
    }
    y += UI_EDGE;
    for (int a = 0; a < 2 && ans[a]; a++, y += UI_ROW_MIN + 2 * UI_ROW_GAP) {
        UiRect r = {x + UI_SLIDER_IN, y, w - 2 * UI_SLIDER_IN, UI_ROW_MIN};
        ui_round_rect(v->l, r, UI_R_ROW, UI_C_RAISED);
        ui_round_border(v->l, r, UI_R_ROW, 2, UI_C_BORDER);
        ui_v_outline(v, r, a == m->answer);
        UiStyle st = ui_v_style(UI_BODY_SIZE * v->k, UI_REGULAR, UI_C_INK);
        ui_text_fit(v->l, r.x + 12, ui_baseline_centred(r.y + r.h * 0.5f, &st), r.w - 24, ans[a], &st, UI_CENTRE);
        ui_v_hit(v, r, UI_HIT_ANSWER, a);
    }
}
