// The page's list in the card: a page opened by a link has its Back button and title over it; then the page's notice,
// the sections, which open and close, and the rows (ui_view_rows.c), scrolled to keep the focus in view; and the open
// list of a row's values over it. doc: docs/dev/reference/ui.md#the-view
#include <math.h>
#include <stdio.h>

#include "ui_hd.h"
#include "ui_strings.h"
#include "ui_theme.h"
#include "ui_view_parts.h"

// ---- the page's title, when a link opened it: returns the height it takes
static float page_title(UiView *v) {
    UiMenu *m = v->m;
    if (m->depth < 2) return 0;
    UiRect r = {v->f.rows.x, v->f.rows.y, UI_BACK, UI_BACK};
    float cy = r.y + UI_BACK * 0.5f, x = r.x + UI_BACK + UI_ROW_GAP;
    if (ui_v_over(v, r)) ui_round_rect(v->l, r, UI_R_ROW, UI_C_HOVER);
    ui_v_arrow(v->l, r.x + UI_BACK * 0.5f, cy, 32, 1, UI_C_SAND);
    ui_v_hit(v, r, UI_HIT_BACK, 0);
    UiStyle st = ui_v_style(32 * v->k, UI_BOLD, UI_C_INK_BRIGHT);
    const char *title = ui_str(cfg_store_table(m->store)->pages[ui_menu_page(m)].label);
    ui_text_fit(v->l, x, ui_baseline_centred(cy, &st), v->f.rows.x + v->f.rows.w - x, title, &st, UI_LEFT);
    return UI_BACK + UI_ROW_GAP * 2;
}

// ---- the page's notice (the Advanced tab's warning) at the list's top; its height (0 without one)
static float notice(UiView *v, UiRect list, float y, int draw) {
    const char *key = cfg_store_table(v->m->store)->pages[ui_menu_page(v->m)].notice;
    if (!key) return 0;
    UiStyle p = ui_v_style(UI_HELP_SIZE * v->k, UI_REGULAR, UI_C_WARN);
    float line = p.size * UI_LINE;
    float h = line * (float)ui_text_wrap(v->l, list.x + 14, y, list.w - 14, line, 0, ui_str(key), &p, draw);
    if (draw) ui_round_rect(v->l, (UiRect){list.x, y, 2.5f, h}, 1.25f, UI_C_WARN);
    return h + UI_ROW_GAP * 2;
}

// ---- sections
static const char *section_title(UiMenu *m, UiItem it, char *buf, size_t cap) {
    if (it.kind == UI_IT_SECTION) return ui_str(cfg_store_table(m->store)->sections[it.index].label);
    if (it.kind == UI_IT_ORDER_HEAD) return ui_str(it.index ? "ui.applies.restart" : "ui.order.title");
    ui_hd_head(m, it.index, buf, cap);
    return buf;
}

static void section(UiView *v, int i, UiRect r, float open, int focus) {
    UiMenu *m = v->m;
    char buf[160];
    float cy = r.y + r.h * 0.5f;
    ui_v_outline(v, r, focus);
    UiStyle st = ui_v_style(UI_HELP_SIZE * v->k, UI_BOLD, UI_C_ACCENT);
    st.tracking = UI_SEC_TRACK;
    ui_text_fit(v->l, r.x + 12, ui_baseline_centred(cy, &st), r.w - 12 - 40, section_title(m, m->items[i], buf, sizeof buf),
                &st, UI_LEFT);
    if (i + 1 >= m->nitems || m->item_head[i + 1] != i) return;   // nothing under it to close
    ui_v_arrow(v->l, r.x + r.w - 24, cy, 24, open - 1, UI_C_MUTED);       // a quarter turn back while closed
    ui_v_hit(v, r, UI_HIT_ITEM, i);
}

// ---- the list
// How far open item i's section is, 1 without one.
static float openness(UiView *v, int i) {
    UiMenu *m = v->m;
    int head = ui_menu_is_head(m->items[i]) ? i : m->item_head[i];
    if (head < 0) return 1;
    int id = ui_menu_head_id(m->items[head]);
    return ui_motion(&m->opening[id], m->closed[id] ? 0.0f : 1.0f, v->o->now_ns);
}

// Lays the items out (UiMenu.item_y / item_h; a closing section's rows close up), keeps the focus in view and the
// scroll in range.
static float place(UiView *v, UiRect list) {
    UiMenu *m = v->m;
    float y = notice(v, list, 0, 0);
    for (int i = 0; i < m->nitems; i++) {
        float open = openness(v, i);
        if (ui_menu_is_head(m->items[i])) {
            m->item_y[i] = y += i ? UI_SEC_TOP : UI_ROW_GAP, m->item_h[i] = UI_SEC_H;
            y += UI_SEC_H + 2 * UI_ROW_GAP * open;
        } else {
            m->item_y[i] = y, m->item_h[i] = ui_v_row_height(v, i);
            y += (m->item_h[i] + UI_ROW_GAP) * open;
        }
    }
    m->list_view_h = list.h, m->list_full_h = y;
    UiLevel *lv = &m->level[m->depth - 1];
    int f = lv->focus;
    if (m->follow && f >= 0 && f < m->nitems) {
        int from = f > 0 && m->item_head[f] == f - 1 ? f - 1 : f;   // a section's first row: its title too
        float top = from ? m->item_y[from] - UI_ROW_GAP : 0, bottom = m->item_y[f] + m->item_h[f] + UI_ROW_GAP;
        if (top < lv->scroll) lv->scroll = top;
        if (bottom - lv->scroll > list.h) lv->scroll = bottom - list.h;
    }
    lv->scroll = fmaxf(fminf(lv->scroll, y - list.h), 0);
    return lv->scroll;
}

static void scroll_bar(UiView *v, UiRect list, float scroll) {
    const UiMenu *m = v->m;
    if (m->list_full_h <= m->list_view_h + 0.5f) return;
    UiRect c = v->f.card;
    float top = list.y + 8, track = list.h - 16, h = fmaxf(track * m->list_view_h / m->list_full_h, 24);
    float at = scroll / (m->list_full_h - m->list_view_h);
    ui_round_rect(v->l, (UiRect){c.x + c.w - 9, top + (track - h) * at, 6, h}, 3, ui_alpha(UI_C_SAND, 0.5f));
}

void ui_v_list(UiView *v) {
    UiMenu *m = v->m;
    UiRect list = v->f.rows;
    float head = page_title(v);
    list.y += head, list.h -= head;
    list.x += UI_ROWS_IN, list.w -= 2 * UI_ROWS_IN;
    float scroll = place(v, list), top = list.y - scroll;
    UiRect box = {v->f.card.x, list.y, v->f.card.w, list.h};
    v->view = box;
    ui_clip(v->l, box);
    notice(v, list, top, 1);
    int focus = m->level[m->depth - 1].focus;
    for (int i = 0; i < m->nitems; i++) {
        float open = openness(v, i), y = top + m->item_y[i], h = m->item_h[i];
        if (y + h < box.y || y > box.y + box.h) continue;
        if (ui_menu_is_head(m->items[i])) {
            section(v, i, (UiRect){list.x, y, list.w, h}, open, i == focus);
            continue;
        }
        if (open <= 0) continue;
        if (open < 1) {   // on its way: what the closed-up height leaves of the row
            float y0 = fmaxf(y, box.y), y1 = fminf(y + h * open, box.y + box.h);
            if (y1 <= y0) continue;
            ui_clip(v->l, (UiRect){box.x, y0, box.w, y1 - y0});
        }
        ui_v_row(v, i, y, i == focus);
        ui_clip(v->l, box);
    }
    ui_clip_none(v->l);
    v->view = v->f.screen;
    scroll_bar(v, list, scroll);
}

// ---- the open list of a row's values, under its control or over it, whichever side has the room
void ui_v_options(UiView *v) {
    UiMenu *m = v->m;
    int f = m->level[m->depth - 1].focus, cur;
    static UiOption opt[UI_MAX_OPTIONS];
    if (!m->list_open || f < 0) return;
    int n = ui_menu_options(m, f, opt, UI_MAX_OPTIONS, &cur);
    float list_top = v->f.rows.y + v->f.rows.h - m->list_view_h, bottom = v->f.card.y + v->f.card.h - 8;
    float y = list_top + m->item_y[f] - m->level[m->depth - 1].scroll;
    UiRect c = ui_v_control(v, (UiRect){v->f.rows.x + UI_ROWS_IN, y, v->f.rows.w - 2 * UI_ROWS_IN, m->item_h[f]});
    float under = bottom - (y + c.h + UI_ROW_GAP), over = y - UI_ROW_GAP - (v->f.card.y + 8), all = (float)n * UI_OPTION_H;
    int down = under >= all || under >= over;
    int shown = (int)fminf((float)n, fmaxf(floorf((down ? under : over) / UI_OPTION_H), 1));
    if (m->option < m->option_top) m->option_top = m->option;
    if (m->option >= m->option_top + shown) m->option_top = m->option - shown + 1;
    if (m->option_top > n - shown) m->option_top = n - shown;
    float h = (float)shown * UI_OPTION_H;
    UiRect box = {c.x, down ? y + c.h + UI_ROW_GAP : y - UI_ROW_GAP - h, c.w, h};
    m->nhits = 0;   // the list takes the mouse; a click outside closes it
    ui_v_hit(v, v->f.screen, UI_HIT_BACK, 0);
    ui_shadow(v->l, box, UI_R_ROW, 4, 9, UI_C_SHADOW);
    ui_round_rect(v->l, box, UI_R_ROW, ui_alpha(UI_C_RAISED, 255.0f / 245.0f));   // the rows under it stay hidden
    for (int k = 0; k < shown; k++) {
        int i = m->option_top + k;
        float cr[4] = {k ? 0 : UI_R_ROW, k ? 0 : UI_R_ROW, k + 1 < shown ? 0 : UI_R_ROW, k + 1 < shown ? 0 : UI_R_ROW};
        UiRect r = {box.x, box.y + (float)k * UI_OPTION_H, box.w, UI_OPTION_H};
        if (i == cur) ui_round_rect4(v->l, r, cr, UI_C_FOCUS);
        else if (i == m->option) ui_round_rect4(v->l, r, cr, UI_C_CURSOR);
        if (k && i != cur && i - 1 != cur) ui_rect(v->l, (UiRect){r.x + 14, r.y, r.w - 28, 1}, UI_C_BORDER);
        if (i == m->option) ui_round_border(v->l, r, UI_R_ROW, 2, i == cur ? UI_C_INK_BRIGHT : UI_C_FOCUS);
        UiStyle st = ui_v_style(24 * v->k, i == cur ? UI_BOLD : UI_REGULAR, i == cur ? UI_C_ACCENT_INK : UI_C_INK);
        float cy = r.y + r.h * 0.5f;
        ui_text_fit(v->l, r.x + 14, ui_baseline_centred(cy, &st), r.w - 28 - (i == cur ? 30 : 0), opt[i].text, &st, UI_LEFT);
        if (i == cur) ui_v_check(v->l, r.x + r.w - 26, cy, 24, UI_C_ACCENT_INK);
        ui_v_hit(v, r, UI_HIT_OPTION, i);
    }
    ui_round_border(v->l, box, UI_R_ROW, 1, UI_C_BORDER);
    if (shown < n) {
        float track = h - 8, t = fmaxf(track * (float)shown / (float)n, 24);
        float at = (float)m->option_top / (float)(n - shown);
        ui_round_rect(v->l, (UiRect){box.x + box.w - 7, box.y + 4 + (track - t) * at, 4, t}, 2, ui_alpha(UI_C_SAND, 0.5f));
    }
}
