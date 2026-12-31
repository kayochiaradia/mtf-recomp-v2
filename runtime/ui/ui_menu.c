// The settings menu's model (see ui_menu.h): pages, focus, dialogs and what each action changes.
// doc: docs/dev/reference/ui.md#the-menu
#include "ui_menu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_hd.h"
#include "ui_pages.h"
#include "ui_strings.h"
#include "ui_upscale.h"
#include "base/latency.h"

static const CfgTable *table(const UiMenu *m) { return cfg_store_table(m->store); }
static UiLevel *top(UiMenu *m) { return &m->level[m->depth - 1]; }

int ui_menu_page(const UiMenu *m) { return m->level[m->depth - 1].page; }

UiPageKind ui_menu_page_kind(const UiMenu *m) {
    const char *id = table(m)->pages[ui_menu_page(m)].id;
    return !strcmp(id, "keys") ? UI_PAGE_KEYS : !strcmp(id, "pad-buttons") ? UI_PAGE_BUTTONS :
           !strcmp(id, "amiibo") ? UI_PAGE_AMIIBO :
           !strcmp(id, "about") ? UI_PAGE_ABOUT : !strcmp(id, "hd-rumble") ? UI_PAGE_HD : UI_PAGE_TABLE;
}

int ui_menu_focusable(const UiMenu *m, int i) {
    if (i < 0 || i >= m->nitems) return 0;
    UiItem it = m->items[i];
    if (m->moving && it.kind != UI_IT_SEAT) return 0;
    // a title over nothing of its own ("After a restart", which heads the players' sections) has nothing to close
    if (ui_menu_is_head(it)) return i + 1 < m->nitems && m->item_head[i + 1] == i;
    int head = m->item_head[i];
    if (head >= 0 && m->closed[ui_menu_head_id(m->items[head])]) return 0;
    return it.kind != UI_IT_FACT && (it.kind != UI_IT_HD || ui_hd_focusable(it.index));
}

int ui_menu_is_head(UiItem it) {
    return it.kind == UI_IT_ORDER_HEAD || it.kind == UI_IT_SECTION || it.kind == UI_IT_HD_HEAD;
}

int ui_menu_head_id(UiItem it) {   // the table's sections first, then the few titles the menu makes itself
    int id = it.kind == UI_IT_SECTION ? it.index : UI_HEADS - 16 + it.index + (it.kind == UI_IT_HD_HEAD ? 4 : 0);
    return id >= 0 && id < UI_HEADS ? id : UI_HEADS - 1;
}

int ui_menu_has_default(const UiMenu *m, int i) {
    if (i < 0 || i >= m->nitems) return 0;
    UiItem it = m->items[i];
    const CfgRow *r = it.kind == UI_IT_ROW ? &table(m)->rows[it.index] : NULL;
    return r ? r->option >= 0 || r->preset : it.kind == UI_IT_KEY || it.kind == UI_IT_BUTTON ||
                                             (it.kind == UI_IT_HD && it.index >= 0);
}

int ui_menu_has_change(const UiMenu *m, int i) {
    if (i < 0 || i >= m->nitems) return 0;
    UiItem it = m->items[i];
    return it.kind == UI_IT_ROW ? table(m)->rows[it.index].kind != CFG_KIND_LINK :
           ui_menu_is_head(it) || (it.kind == UI_IT_HD && ui_hd_control(m, it.index, NULL, NULL) != UI_HD_ACTION);
}

static void note(UiMenu *m, uint64_t now, const char *text) {
    snprintf(m->note, sizeof m->note, "%s", text);
    m->note_until_ns = now + 4000000000ull;
}

void ui_menu_init(UiMenu *m, CfgStore *store) {
    UiAmiibo *a = m->amiibo;
    memset(m, 0, sizeof *m);
    m->amiibo = a;
    m->store = store;
    m->ntabs = cfg_menu_tabs(store, m->tabs, UI_MAX_TABS);
    m->depth = 1;
    m->level[0] = (UiLevel){m->ntabs ? m->tabs[0] : 0, -1, 0};
    m->follow = 1;
}

void ui_menu_free(UiMenu *m) { ui_pages_free(m); }

void ui_menu_opened(UiMenu *m) {
    m->moving = 0;
    m->dialog = UI_DLG_NONE, m->restart_later = 0, m->want_close = m->want_restart = 0, m->note[0] = 0;
    m->follow = 1, m->list_open = 0;
}

// ---- the items of the page shown
static void push(UiMenu *m, UiItemKind k, int index) {
    if (m->nitems < UI_MAX_ITEMS) m->items[m->nitems++] = (UiItem){(uint8_t)k, (int16_t)index};
}

static void table_items(UiMenu *m) {
    int secs[32], ns = cfg_menu_page_sections(m->store, ui_menu_page(m), secs, 32);
    for (int k = 0; k < ns; k++) {
        int rows[64], nr = cfg_menu_section_rows(m->store, secs[k], rows, 64), titled = 0;
        for (int r = 0; r < nr; r++) {
            CfgRowState st;
            cfg_menu_row_state(m->store, rows[r], &st);
            if (st.shown != CFG_SHOWN) continue;
            if (!titled && table(m)->sections[secs[k]].label) push(m, UI_IT_SECTION, secs[k]);
            titled = 1;
            push(m, UI_IT_ROW, rows[r]);
        }
    }
}

void ui_menu_refresh(UiMenu *m, uint64_t now_ns) {
    // Keep the same control selected if another row appears or disappears above it (e.g. scene scale).
    int old = top(m)->focus, keep = -1;
    UiItem was_on = {0};
    if (old >= 0 && old < m->nitems) was_on = m->items[old], keep = 1;
    m->nitems = 0;
    if (!strcmp(table(m)->pages[ui_menu_page(m)].id, "players")) {
        uint32_t was = m->seats.generation;
        input_seats(&m->seats);
        if (m->moving && was != m->seats.generation) {
            m->moving = 0;
            note(m, now_ns, ui_str("ui.order.changed"));
        }
        push(m, UI_IT_ORDER_HEAD, 0);
        for (int i = 0; i < INPUT_PLAYERS; i++) push(m, UI_IT_SEAT, i);
        push(m, UI_IT_ORDER_HEAD, 1);
    } else m->moving = 0;
    switch (ui_menu_page_kind(m)) {
    case UI_PAGE_KEYS: ui_pages_keys(m); break;
    case UI_PAGE_BUTTONS: ui_pages_buttons(m); break;
    case UI_PAGE_AMIIBO: ui_pages_amiibo(m); break;
    case UI_PAGE_ABOUT: ui_pages_about(m); break;
    case UI_PAGE_HD: ui_hd_items(m); break;
    default: table_items(m); break;
    }
    for (int i = 0, head = -1; i < m->nitems; i++) {
        if (ui_menu_is_head(m->items[i])) head = i;
        else if (m->items[i].kind == UI_IT_HD && m->items[i].index < 0) head = -1;   // the page's own rows, no card's
        m->item_head[i] = (int16_t)(head == i ? -1 : head);
    }
    UiLevel *l = top(m);
    if (keep >= 0)
        for (int i = 0; i < m->nitems; i++)
            if (m->items[i].kind == was_on.kind && m->items[i].index == was_on.index) { l->focus = i; break; }
    if (!ui_menu_focusable(m, l->focus)) {   // the focused row went away (or none yet): the nearest one
        int f = l->focus < 0 ? 0 : l->focus >= m->nitems ? m->nitems - 1 : l->focus, first = l->focus < 0;
        while (f < m->nitems && !ui_menu_focusable(m, f)) f++;
        while (first && f + 1 < m->nitems && ui_menu_is_head(m->items[f]) && ui_menu_focusable(m, f + 1)) f++;   // a row, not its section's title
        if (f >= m->nitems)
            for (f = m->nitems - 1; f >= 0 && !ui_menu_focusable(m, f); f--) {}
        l->focus = f;
    }
    if (m->list_open) {   // its row went, or it has fewer values now
        int cur, n = ui_menu_options(m, l->focus, NULL, 0, &cur);
        if (!n) m->list_open = 0;
        else if (m->option >= n) m->option = n - 1;
    }
    if (m->note[0] && now_ns >= m->note_until_ns) m->note[0] = 0;
}

// ---- values
static int same(const char *a, const char *b) {
    char *ea, *eb;
    long long x = strtoll(a, &ea, 0), y = strtoll(b, &eb, 0);
    return *a && *b && !*ea && !*eb ? x == y : !strcmp(a, b);
}

// The row's values (its choices then its list's items) and which one is current; how many.
static int choices(UiMenu *m, int row, CfgChoiceItem *c, int cap, int *cur) {
    CfgRowState st;
    cfg_menu_row_state(m->store, row, &st);
    int n = cfg_menu_choices(m->store, row, c, cap);
    if (n > cap) n = cap;
    *cur = -1;
    for (int i = 0; i < n; i++)
        if (same(c[i].value, st.value)) *cur = i;
    return n;
}

void ui_menu_value_text(UiMenu *m, int row, char *out, size_t cap) {
    const CfgRow *r = &table(m)->rows[row];
    CfgRowState st;
    cfg_menu_row_state(m->store, row, &st);
    out[0] = 0;
    if (r->kind == CFG_KIND_TOGGLE) {
        snprintf(out, cap, "%s", ui_str(same(st.value, "0") ? "value.off" : "value.on"));
    } else if (r->kind == CFG_KIND_SLIDER) {
        snprintf(out, cap, "%s%s%s", st.value, r->unit ? " " : "", r->unit ? ui_str(r->unit) : "");
    } else if (st.value_text) {
        snprintf(out, cap, "%s", ui_str(st.value_text));
    } else if (r->kind == CFG_KIND_CHOICE) {
        CfgChoiceItem c[UI_MAX_OPTIONS];
        int cur, n = choices(m, row, c, UI_MAX_OPTIONS, &cur);
        snprintf(out, cap, "%s", cur >= 0 && cur < n ? (c[cur].label ? ui_str(c[cur].label) : c[cur].name) : st.value);
    }
    char label[160];
    snprintf(label, sizeof label, "%s", out);
    if (same(r->id, "low-latency") && same(st.value, "auto")) {
        const LatencyProvider *p = latency_provider();
        snprintf(out, cap, "%s", p == &latency_own ? ui_str("ui.latency.own") : p->name);
    } else ui_upscale_value_text(m, row, st.value, label, out, cap);
}

int ui_menu_options(UiMenu *m, int item, UiOption *out, int cap, int *cur) {
    *cur = -1;
    if (item < 0 || item >= m->nitems) return 0;
    UiItem it = m->items[item];
    if (it.kind == UI_IT_HD) return ui_hd_options(it.index, out, cap, cur);
    if (it.kind != UI_IT_ROW) return 0;
    const CfgRow *r = &table(m)->rows[it.index];
    if (r->kind != CFG_KIND_CHOICE && r->kind != CFG_KIND_PRESET) return 0;
    CfgChoiceItem c[UI_MAX_OPTIONS];
    int n = choices(m, it.index, c, UI_MAX_OPTIONS, cur);
    for (int i = 0; i < n && i < cap; i++) {
        const char *label = c[i].label ? ui_str(c[i].label) : c[i].name;
        snprintf(out[i].text, sizeof out[i].text, "%s", label);
        ui_upscale_value_text(m, it.index, c[i].value, label, out[i].text, sizeof out[i].text);
    }
    return n;
}

void ui_menu_value_help(UiMenu *m, int row, char *out, size_t cap) {
    const CfgRow *r = &table(m)->rows[row];
    out[0] = 0;
    if (r->kind == CFG_KIND_CHOICE || r->kind == CFG_KIND_PRESET) {
        CfgChoiceItem c[UI_MAX_OPTIONS];
        int cur, n = choices(m, row, c, UI_MAX_OPTIONS, &cur);
        if (cur >= 0 && cur < n && c[cur].help) snprintf(out, cap, "%s", ui_str(c[cur].help));
    }
    if (same(r->id, "low-latency") && latency_requested() && latency_provider() == &latency_own)
        snprintf(out, cap, "%s %s", ui_str("ui.latency.unavailable"), ui_str("ui.latency.own"));
    else ui_upscale_value_help(m, row, out, cap);
}

void ui_menu_default_text(UiMenu *m, int row, char *out, size_t cap) {
    const CfgRow *r = &table(m)->rows[row];
    out[0] = 0;
    for (int l = 0; r->preset && l < r->preset->nlevels; l++) {   // a preset: the level of every row's default
        const CfgPreset *p = r->preset;
        int all = 1;
        for (int k = 0; k < p->nmembers && all; k++)
            all = same(p->levels[l].values[k], cfg_store_default(m->store, table(m)->rows[p->members[k]].option));
        if (all) {
            snprintf(out, cap, "%s", ui_str(p->levels[l].label));
            return;
        }
    }
    if (r->option < 0) return;
    const char *d = cfg_store_default(m->store, r->option);
    if (r->kind == CFG_KIND_TOGGLE) {
        snprintf(out, cap, "%s", ui_str(same(d, "0") ? "value.off" : "value.on"));
        return;
    }
    if (r->kind == CFG_KIND_LINK) {
        snprintf(out, cap, "%s", r->value_default ? ui_str(r->value_default) : d);
        return;
    }
    if (same(r->id, "upscale-quality") && same(d, "native")) {
        snprintf(out, cap, "%s", ui_upscale_native_name(m));
        return;
    }
    for (int c = 0; c < r->nchoices; c++)
        if (same(r->choices[c].value, d)) {
            snprintf(out, cap, "%s", ui_str(r->choices[c].label));
            return;
        }
    snprintf(out, cap, "%s", d);
}

int ui_menu_restart_count(UiMenu *m) {
    int rows[64];
    return cfg_menu_restart_list(m->store, rows, 64);
}

static void say_unsaved(UiMenu *m, uint64_t now) {
    if (cfg_store_unsaved(m->store)) note(m, now, ui_str("ui.note.unsaved"));
}

// A refusal's text: "[code] English sentence" from a module's check shows ui.refused.<code> in the menu's language;
// without a code, or a code with no text, the sentence as it is.
static void refusal(UiMenu *m, const char *why, uint64_t now) {
    char key[96], text[320];
    const char *end = why[0] == '[' ? strchr(why, ']') : NULL;
    if (end && end - why < 60) {
        snprintf(key, sizeof key, "ui.refused.%.*s", (int)(end - why - 1), why + 1);
        const char *t = ui_str(key);
        snprintf(text, sizeof text, "%s", t != key ? t : end[1] == ' ' ? end + 2 : end + 1);
    } else {
        snprintf(text, sizeof text, "%s", why);
    }
    note(m, now, text);
}

int ui_menu_set(UiMenu *m, int row, const char *value, uint64_t now) {
    char why[256] = "";
    CfgSetResult r = cfg_menu_set(m->store, row, value, why, sizeof why);
    if (r == CFG_SET_DONE) m->changes++, say_unsaved(m, now);
    else if (r == CFG_SET_BAD_VALUE) refusal(m, why, now);
    return r == CFG_SET_DONE;
}

static void open_page(UiMenu *m, int page) {
    if (m->depth >= UI_DEPTH || page < 0) return;
    m->level[m->depth++] = (UiLevel){page, -1, 0};
    m->follow = 1;
    ui_pages_opened(m);
}

// One step of a row's value: dir -1 / +1 (a choice wraps around, a slider stops at its ends); 0: what A does
// (nothing on a slider: a click on its name only takes the focus there).
static void change(UiMenu *m, int row, int dir, uint64_t now) {
    const CfgRow *r = &table(m)->rows[row];
    CfgRowState st;
    cfg_menu_row_state(m->store, row, &st);
    if (r->kind == CFG_KIND_LINK) {
        if (dir >= 0) open_page(m, r->opens);
        return;
    }
    if (r->kind == CFG_KIND_TOGGLE) {
        ui_menu_set(m, row, same(st.value, "0") ? "1" : "0", now);
    } else if (r->kind == CFG_KIND_SLIDER) {
        if (!dir) return;
        long long v = strtoll(st.value, NULL, 0) + dir * (r->step ? r->step : 1);
        char s[32];
        snprintf(s, sizeof s, "%lld", v < r->lo ? r->lo : v > r->hi ? r->hi : v);
        ui_menu_set(m, row, s, now);
    } else if (r->kind == CFG_KIND_CHOICE || r->kind == CFG_KIND_PRESET) {   // a preset's levels, Custom while it is
        CfgChoiceItem c[UI_MAX_OPTIONS];
        int cur, n = choices(m, row, c, UI_MAX_OPTIONS, &cur);
        if (n <= 0) return;
        int next = cur < 0 ? 0 : ((cur + (dir ? dir : 1)) % n + n) % n;
        ui_menu_set(m, row, c[next].value, now);
    }
}

static void slide(UiMenu *m, int row, int thousandths, uint64_t now) {
    const CfgRow *r = &table(m)->rows[row];
    if (r->kind != CFG_KIND_SLIDER) return;
    long long step = r->step ? r->step : 1;
    long long v = r->lo + ((r->hi - r->lo) * thousandths + 500) / 1000;
    v = r->lo + (v - r->lo + step / 2) / step * step;
    char s[32];
    snprintf(s, sizeof s, "%lld", v < r->lo ? r->lo : v > r->hi ? r->hi : v);
    ui_menu_set(m, row, s, now);
}

// ---- the open list of a row's values
static void open_list(UiMenu *m, int item) {
    int cur;
    if (!ui_menu_options(m, item, NULL, 0, &cur)) return;
    m->list_open = 1, m->option = cur < 0 ? 0 : cur, m->option_top = 0, m->follow = 1;
}

static void take_option(UiMenu *m, int item, int k, uint64_t now) {
    UiItem it = m->items[item];
    m->list_open = 0;
    if (it.kind == UI_IT_HD) {
        ui_hd_choose(it.index, k);
        return;
    }
    CfgChoiceItem c[UI_MAX_OPTIONS];
    int cur, n = choices(m, it.index, c, UI_MAX_OPTIONS, &cur);
    if (k >= 0 && k < n) ui_menu_set(m, it.index, c[k].value, now);
}

static void list_act(UiMenu *m, UiAct a, uint64_t now) {
    int item = top(m)->focus, cur, n = ui_menu_options(m, item, NULL, 0, &cur);
    int by = a.kind == UI_ACT_UP ? -1 : a.kind == UI_ACT_DOWN ? 1 : a.kind == UI_ACT_SCROLL ? -a.arg : 0;
    if (by) {
        m->option = m->option + by < 0 ? 0 : m->option + by >= n ? n - 1 : m->option + by;
        return;
    }
    switch (a.kind) {
    case UI_ACT_OPTION_POINT: if (a.arg >= 0 && a.arg < n) m->option = a.arg; break;
    case UI_ACT_OPTION: take_option(m, item, a.arg, now); break;
    case UI_ACT_ACCEPT: take_option(m, item, m->option, now); break;
    case UI_ACT_BACK: m->list_open = 0; break;
    default: break;
    }
}

static void fold(UiMenu *m, int head, int dir) {   // dir -1 closes the section, 1 opens it, 0 the other way
    uint8_t *c = &m->closed[ui_menu_head_id(m->items[head])];
    *c = (uint8_t)(dir ? dir < 0 : !*c);
    m->follow = 1;
}

// ---- navigation
static void move(UiMenu *m, int dir, int steps) {
    UiLevel *l = top(m);
    int f = l->focus;
    for (int s = 0; s < steps; s++) {
        int g = f + dir;
        while (g >= 0 && g < m->nitems && !ui_menu_focusable(m, g)) g += dir;
        if (g < 0 || g >= m->nitems) break;
        f = g;
    }
    l->focus = f, m->follow = 1;
}

static void go_tab(UiMenu *m, int t) {
    if (!m->ntabs) return;
    m->moving = 0;
    m->tab = (t % m->ntabs + m->ntabs) % m->ntabs;
    m->depth = 1;
    m->level[0] = (UiLevel){m->tabs[m->tab], -1, 0};
    m->follow = 1;
    ui_pages_opened(m);
}

static void back(UiMenu *m) {
    if (m->depth > 1) {
        m->depth--, m->follow = 1;
        return;
    }
    if (ui_menu_restart_count(m) && !m->restart_later) {
        m->dialog = UI_DLG_RESTART, m->answer = 0;
        return;
    }
    m->want_close = 1;
}

static void answer(UiMenu *m, int a, uint64_t now) {
    UiDialog d = m->dialog;
    m->dialog = UI_DLG_NONE;
    if (d == UI_DLG_RESTORE && a == 0) {
        int n = cfg_menu_restore(m->store, CFG_RESTORE_PAGE, m->level[0].page);
        m->changes += (uint32_t)n;
        char text[160], num[16];
        snprintf(num, sizeof num, "%d", n);
        note(m, now, ui_strf(text, sizeof text, "ui.note.restored", "n", num, NULL));
        if (n) say_unsaved(m, now);
    } else if (d == UI_DLG_RESTART) {
        if (a == 0) m->want_restart = 1;
        else m->restart_later = 1;
        m->want_close = 1;
    }
}

// What A, a click and X do to the focused item.
static void accept(UiMenu *m, int item, int dir, uint64_t now) {
    UiItem it = m->items[item];
    if (it.kind == UI_IT_SEAT) {
        const InputSeat *seat = &m->seats.seat[it.index];
        m->note[0] = 0;
        if (m->moving == it.index + 1) m->moving = 0;
        else if (!seat->movable || (!m->moving && !seat->occupied)) note(m, now, ui_str("ui.order.unavailable"));
        else if (!m->moving) m->moving = it.index + 1;
        else {
            int ok = input_move(m->moving - 1, it.index, m->seats.generation);
            m->moving = 0;
            if (!ok) note(m, now, ui_str("ui.order.changed"));
            input_seats(&m->seats);
        }
    } else if (ui_menu_is_head(it)) fold(m, item, 0);
    else if (!dir && ui_menu_options(m, item, NULL, 0, &(int){0})) open_list(m, item);
    else if (it.kind == UI_IT_ROW) change(m, it.index, dir, now);
    else if (it.kind == UI_IT_KEY) m->dialog = UI_DLG_KEY, m->capture = it.index;
    else if (it.kind == UI_IT_BUTTON) m->dialog = UI_DLG_BUTTON, m->capture = it.index;
    else if (it.kind == UI_IT_AMIIBO) ui_pages_amiibo_hold(m, it.index, now);
    else if (it.kind == UI_IT_HD) ui_hd_change(m, it.index, dir, now);
}

static void to_default(UiMenu *m, int item, uint64_t now) {
    UiItem it = m->items[item];
    if (it.kind == UI_IT_ROW && (table(m)->rows[it.index].option >= 0 || table(m)->rows[it.index].preset)) {
        int n = cfg_menu_restore(m->store, CFG_RESTORE_ROW, it.index);
        m->changes += (uint32_t)n;
        if (n) say_unsaved(m, now);
    } else if (it.kind == UI_IT_KEY) {
        ui_pages_key_set(m, it.index, -1, now);
    } else if (it.kind == UI_IT_BUTTON) {
        ui_pages_button_set(m, it.index, it.index, now);
    } else if (it.kind == UI_IT_HD) {
        ui_hd_default(m, it.index, now);
    }
}

static void dialog_act(UiMenu *m, UiAct a, uint64_t now) {
    if (m->dialog == UI_DLG_KEY || m->dialog == UI_DLG_BUTTON) {
        if (a.kind == UI_ACT_KEY) ui_pages_key_set(m, m->capture, a.arg, now);
        if (a.kind == UI_ACT_BUTTON) ui_pages_button_set(m, m->capture, a.arg, now);
        if (a.kind == UI_ACT_KEY || a.kind == UI_ACT_BUTTON || a.kind == UI_ACT_BACK || a.kind == UI_ACT_ANSWER || a.kind == UI_ACT_CLOSE)
            m->dialog = UI_DLG_NONE;
        return;
    }
    switch (a.kind) {
    case UI_ACT_LEFT: case UI_ACT_UP: m->answer = 0; break;
    case UI_ACT_RIGHT: case UI_ACT_DOWN: m->answer = 1; break;
    case UI_ACT_ACCEPT: answer(m, m->answer, now); break;
    case UI_ACT_ANSWER: answer(m, a.arg, now); break;
    case UI_ACT_BACK: case UI_ACT_CLOSE: answer(m, 1, now); break;
    default: break;
    }
}

void ui_menu_act(UiMenu *m, UiAct a, uint64_t now) {
    if (m->dialog) {
        dialog_act(m, a, now);
        return;
    }
    if (m->list_open && a.kind != UI_ACT_CLOSE) {
        list_act(m, a, now);
        return;
    }
    m->list_open = 0;
    UiLevel *l = top(m);
    int f = l->focus;
    if (m->moving) {
        if (a.kind == UI_ACT_BACK) {
            m->moving = 0;
            return;
        }
        int item = a.kind == UI_ACT_CLICK ? a.arg : f;
        if (a.kind == UI_ACT_RESTORE_TAB || a.kind == UI_ACT_DEFAULT || a.kind == UI_ACT_LEFT ||
            a.kind == UI_ACT_RIGHT || a.kind == UI_ACT_SLIDE) return;
        if ((a.kind == UI_ACT_ACCEPT || a.kind == UI_ACT_CLICK) &&
            (item < 0 || item >= m->nitems || m->items[item].kind != UI_IT_SEAT)) {
            m->moving = 0;
            return;
        }
    }
    switch (a.kind) {
    case UI_ACT_UP: move(m, -1, 1); break;
    case UI_ACT_DOWN: move(m, 1, 1); break;
    case UI_ACT_LEFT:
    case UI_ACT_RIGHT:
        if (ui_menu_focusable(m, f) && ui_menu_is_head(m->items[f])) fold(m, f, a.kind == UI_ACT_LEFT ? -1 : 1);
        else if (ui_menu_focusable(m, f) && m->items[f].kind == UI_IT_ROW)
            change(m, m->items[f].index, a.kind == UI_ACT_LEFT ? -1 : 1, now);
        else if (ui_menu_focusable(m, f) && m->items[f].kind == UI_IT_HD && m->items[f].index != UI_HD_TEST)
            ui_hd_change(m, m->items[f].index, a.kind == UI_ACT_LEFT ? -1 : 1, now);
        break;
    case UI_ACT_ACCEPT: if (ui_menu_focusable(m, f)) accept(m, f, 0, now); break;
    case UI_ACT_BACK: back(m); break;
    case UI_ACT_CLOSE: m->depth = 1, back(m); break;
    case UI_ACT_TAB_PREV: go_tab(m, m->tab - 1); break;
    case UI_ACT_TAB_NEXT: go_tab(m, m->tab + 1); break;
    case UI_ACT_TAB: go_tab(m, a.arg); break;
    case UI_ACT_DEFAULT: if (ui_menu_focusable(m, f)) to_default(m, f, now); break;
    case UI_ACT_RESTORE_TAB: m->dialog = UI_DLG_RESTORE, m->answer = 1; break;
    case UI_ACT_POINT:   // a section's title leaves the help card as it is
        if (ui_menu_focusable(m, a.arg) && !ui_menu_is_head(m->items[a.arg])) l->focus = a.arg, m->follow = 0; break;
    case UI_ACT_CLICK:
        if (!ui_menu_focusable(m, a.arg)) break;
        l->focus = a.arg, m->follow = 0;
        accept(m, a.arg, a.arg2, now);
        break;
    case UI_ACT_SLIDE:
        if (!ui_menu_focusable(m, a.arg)) break;
        l->focus = a.arg, m->follow = 0;
        if (m->items[a.arg].kind == UI_IT_ROW) slide(m, m->items[a.arg].index, a.arg2, now);
        else if (m->items[a.arg].kind == UI_IT_HD) ui_hd_slide(m->items[a.arg].index, (float)a.arg2 / 1000.0f);
        break;
    case UI_ACT_SCROLL: l->scroll -= (float)a.arg * 92.0f, m->follow = 0; break;
    default: break;
    }
}
