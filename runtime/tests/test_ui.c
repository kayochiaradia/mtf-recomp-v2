// Self-tests of the settings menu (runtime/ui): the CPU drawing against the golden picture, the menu's model, its
// controls, the controller applet's screen, the overlay's mailbox, and the appliers of the settings it makes live.
// doc: docs/dev/reference/ui.md#how-to-test-it
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend/gfx_overlay.h"
#include "backend/gfx_perf.h"
#include "backend/gfx_upscale.h"
#include "base/cfg.h"
#include "base/cfg_menu.h"
#include "base/cfg_store.h"
#include "base/log.h"
#include "base/perf_frames.h"
#include "input/pad.h"
#include "input/pad_hd_page.h"
#include "nvn/nvn_front.h"
#include "nvn/nvn_pace.h"
#include "platform/platform.h"
#include "selftest.h"
#include "stb_image.h"
#include "ui/ui_applet.h"
#include "ui/ui_frame.h"
#include "ui/ui_hd.h"
#include "ui/ui_input.h"
#include "ui/ui_main.h"
#include "ui/ui_menu.h"
#include "ui/ui_raster.h"
#include "ui/ui_render.h"
#include "ui/ui_strings.h"
#include "ui/ui_text.h"
#include "ui/ui_theme.h"
#include "ui/ui_upscale.h"
#include "ui/ui_view.h"
#include "vk/vk_backend.h"
#include "vk/vk_int.h"

// ---- the golden picture: the scene drawn now against docs/images/ui-golden.png, within a tolerance (the float
// rounding of another compiler or CPU moves an edge pixel or two, never the picture)
#define GOLDEN_MAX_OFF 24        // a channel further than this from the golden one makes the pixel "off"
#define GOLDEN_OFF_SHARE 0.002   // at most 0.2% of the pixels off
#define GOLDEN_MEAN 0.6          // and the mean difference per channel at most this

// The file at `rel` in the nearest folder above the executable that has it.
static int project_file(const char *rel, char *out, size_t cap) {
    char d[1024];
    if (!plat_exe_dir(d, sizeof d)) return 0;
    for (int up = 0; up < 6; up++) {
        snprintf(out, cap, "%s/%s", d, rel);
        if (plat_file_exists(out)) return 1;
        char *s = strrchr(d, '/'), *b = strrchr(d, '\\');
        if (b > s) s = b;
        if (!s) break;
        *s = 0;
    }
    return 0;
}

void st_golden_fonts(void) {
    CfgStore *run = cfg_main();   // the project's font set (an earlier test points font-dir at its own fonts)
    cfg_set("font-dir", cfg_store_default(run, cfg_store_find(run, "font-dir")), "self-tests");
}

void st_golden_check(const char *name, const uint8_t *now, uint32_t want_w, uint32_t want_h, const char *rel) {
    char path[1200];
    uint64_t n = 0;
    uint8_t *file = project_file(rel, path, sizeof path) ? plat_file_read(path, &n) : NULL;
    int w = 0, h = 0, comp = 0;
    uint8_t *gold = file ? stbi_load_from_memory(file, (int)n, &w, &h, &comp, 3) : NULL;
    if (!gold) rt_say("selftest: %s: %s cannot be read", name, rel);
    CHECK(gold != NULL);
    CHECK_EQ(w, want_w);
    CHECK_EQ(h, want_h);
    if (now && gold && w == (int)want_w && h == (int)want_h) {
        uint64_t off = 0, sum = 0, px = (uint64_t)w * (uint64_t)h;
        for (uint64_t i = 0; i < px; i++) {
            int worst = 0;
            for (int k = 0; k < 3; k++) {
                int d = abs((int)now[i * 3 + k] - (int)gold[i * 3 + k]);
                sum += (uint64_t)d;
                if (d > worst) worst = d;
            }
            off += worst > GOLDEN_MAX_OFF;
        }
        double mean = (double)sum / (double)(px * 3);
        rt_log("selftest: %s: %llu of %llu pixels off by more than %d, mean difference %.3f", name,
               (unsigned long long)off, (unsigned long long)px, GOLDEN_MAX_OFF, mean);
        CHECK((double)off <= GOLDEN_OFF_SHARE * (double)px);
        CHECK(mean <= GOLDEN_MEAN);
    }
    stbi_image_free(gold);
    free(file);
}

static void t_golden(Cpu *c) {
    (void)c;
    char why[256];
    uint8_t *now = malloc((size_t)UI_GOLDEN_W * UI_GOLDEN_H * 3);
    CHECK(now != NULL);
    if (!now) return;
    st_golden_fonts();
    int drawn = ui_render_golden(now, UI_GOLDEN_W, UI_GOLDEN_H, why, sizeof why);
    if (!drawn) rt_say("selftest: ui-golden: %s (the font set: uv run python tools/fonts/build_fonts.py)", why);
    CHECK(drawn);
    st_golden_check("ui-golden", drawn ? now : NULL, UI_GOLDEN_W, UI_GOLDEN_H, "docs/images/ui-golden.png");
    free(now);
}

// ---- the controller applet's screen (ui_render_applet's request: players 1 and 2 of up to 4 in, the game's colours):
// opaque over the game, each card topped with its player's colour; the strap guide has no cards
static int near(const uint8_t *px, uint32_t rgba) {
    for (int k = 0; k < 3; k++)
        if (abs((int)px[k] - (int)(rgba >> (8 * k) & 0xff)) > 12) return 0;
    return 1;
}

static void t_applet_screen(Cpu *c) {
    (void)c;
    const uint32_t w = 1920, h = 1080;   // virtual units are pixels
    uint8_t *rgb = malloc((size_t)w * h * 3);
    CHECK(rgb != NULL);
    if (!rgb) return;
    char why[256];
    CfgStore *run = cfg_main();
    cfg_set("font-dir", cfg_store_default(run, cfg_store_find(run, "font-dir")), "self-tests");
    static const uint32_t COLOR[4] = {UI_RGBA(230, 60, 50, 255), UI_RGBA(40, 110, 230, 255),
                                      UI_RGBA(240, 200, 40, 255), UI_RGBA(60, 190, 90, 255)};
    for (UiAppletSample sample = UI_SAMPLE_PLAYERS; sample < UI_SAMPLE_COUNT; sample++) {
        CHECK(ui_render_applet(rgb, w, h, sample, why, sizeof why));
        const uint8_t *corner = rgb + ((size_t)8 * w + 8) * 3;   // the backdrop drawn under it is lighter than 14
        if (sample == UI_SAMPLE_STRAP) CHECK(corner[0] < 14 && corner[1] < 14 && corner[2] < 14);
        else {
            CHECK(near(corner, UI_RGBA(50, 50, 50, 255)));
            CHECK(near(rgb + ((size_t)(h / 2) * w + 8) * 3, UI_RGBA(241, 241, 241, 255)));
        }
        for (int i = 0; i < 4; i++) {
            UiRect r = ui_applet_card((UiRect){0, 0, UI_VW, UI_VH}, 4, i);
            const uint8_t *bar = rgb + ((size_t)(r.y + 3) * w + (size_t)(r.x + r.w * 0.5f)) * 3;
            CHECK_EQ(near(bar, COLOR[i]), sample == UI_SAMPLE_PLAYERS);
        }
    }
    free(rgb);
}

// ---- the menu's model on a store of the run's table (no settings file: nothing is written)
static const char *no_env(void *ctx, const char *name) {
    (void)ctx, (void)name;
    return NULL;
}

static CfgStore *fresh_store(void) {
    char *argv[] = {"mtf-recomp"};
    CfgSources src = {1, argv, ".", no_env, NULL, NULL, NULL};
    return cfg_store_new(&CFG_TABLE, &src);
}

static const char *value_of(CfgStore *s, const char *row) {
    static CfgRowState st;
    cfg_menu_row_state(s, cfg_menu_row(s, row), &st);
    return st.value;
}

static int focused_row(UiMenu *m) {
    int f = m->level[m->depth - 1].focus;
    return f >= 0 && f < m->nitems && m->items[f].kind == UI_IT_ROW ? m->items[f].index : -1;
}

static void act(UiMenu *m, UiActKind k, int arg) {
    ui_menu_act(m, (UiAct){k, arg, 0}, 1);
    ui_menu_refresh(m, 1);
}

static int refuse_taken(void *ctx, const CfgStore *s, const char *key, const char *value, char *why, size_t cap) {
    (void)ctx, (void)s, (void)key;
    if (strcmp(value, "keyboard")) return 1;
    return snprintf(why, cap, "[controller-taken] player1 and player2 both name the controller keyboard"), 0;
}

static void t_menu(Cpu *c) {
    (void)c;
    ui_strings_language("en");
    CfgStore *s = fresh_store();
    UiMenu m = {0};
    ui_menu_init(&m, s);
    int tabs[UI_MAX_TABS];
    CHECK_EQ(m.ntabs, cfg_menu_tabs(s, tabs, UI_MAX_TABS));
    ui_menu_refresh(&m, 1);
    CHECK(!strcmp(cfg_store_table(s)->pages[ui_menu_page(&m)].id, "display"));   // the first tab
    CHECK_EQ(focused_row(&m), cfg_menu_row(s, "fullscreen"));   // its first row
    act(&m, UI_ACT_RIGHT, 0);
    CHECK(!strcmp(value_of(s, "fullscreen"), "1"));
    CHECK_EQ(m.changes, 1);
    act(&m, UI_ACT_DEFAULT, 0);                                // X / Backspace: the game's default again
    CHECK(!strcmp(value_of(s, "fullscreen"), "0"));
    act(&m, UI_ACT_DOWN, 0);
    CHECK(ui_menu_is_head(m.items[m.level[0].focus]));         // the next section's title
    act(&m, UI_ACT_ACCEPT, 0);                                 // A closes it: its rows take no focus
    CHECK(m.closed[ui_menu_head_id(m.items[m.level[0].focus])] == 1 && !ui_menu_focusable(&m, m.level[0].focus + 1));
    act(&m, UI_ACT_RIGHT, 0);                                  // right opens it
    act(&m, UI_ACT_DOWN, 0);
    CHECK_EQ(focused_row(&m), cfg_menu_row(s, "present-mode"));   // V-Sync, its first row
    act(&m, UI_ACT_ACCEPT, 0);                                 // A on a choice row lists its values, on its own
    CHECK(m.list_open && m.option == 0 && !strcmp(value_of(s, "present-mode"), "fifo"));
    act(&m, UI_ACT_DOWN, 0);
    act(&m, UI_ACT_BACK, 0);                                   // B closes the list: nothing changed
    CHECK(!m.list_open && !m.want_close && !strcmp(value_of(s, "present-mode"), "fifo"));
    act(&m, UI_ACT_ACCEPT, 0);
    act(&m, UI_ACT_UP, 0);
    CHECK_EQ(m.option, 0);                                      // it stops at its ends
    act(&m, UI_ACT_DOWN, 0);
    act(&m, UI_ACT_ACCEPT, 0);
    CHECK(!m.list_open);
    CHECK(!strcmp(value_of(s, "present-mode"), "mailbox"));   // the default fifo (On) is the first; mailbox next
    CHECK_EQ(ui_menu_restart_count(&m), 0);                     // both live: nothing waits
    act(&m, UI_ACT_RESTORE_TAB, 0);
    CHECK_EQ(m.dialog, UI_DLG_RESTORE);
    CHECK_EQ(m.answer, 1);                                      // Cancel is the safe answer, focused first
    act(&m, UI_ACT_LEFT, 0);
    act(&m, UI_ACT_ACCEPT, 0);
    CHECK_EQ(m.dialog, UI_DLG_NONE);
    CHECK(!strcmp(value_of(s, "present-mode"), "fifo"));
    CHECK(m.note[0] != 0);
    act(&m, UI_ACT_TAB_NEXT, 0);                               // Graphics
    CHECK(!strcmp(cfg_store_table(s)->pages[ui_menu_page(&m)].id, "graphics"));
    act(&m, UI_ACT_TAB_NEXT, 0);                               // Sound
    CHECK(!strcmp(cfg_store_table(s)->pages[ui_menu_page(&m)].id, "sound"));
    CHECK_EQ(focused_row(&m), cfg_menu_row(s, "volume"));      // its first row, live
    uint32_t changes = m.changes;
    act(&m, UI_ACT_ACCEPT, 0);                                 // A, or a click on its name: a slider does not move
    CHECK_EQ(m.changes, changes);
    cfg_store_load(s, ".");                                     // a settings file that cannot be written
    act(&m, UI_ACT_LEFT, 0);
    CHECK_EQ(m.changes, changes + 1);
    CHECK(!strcmp(m.note, ui_str("ui.note.unsaved")));
    while (focused_row(&m) != cfg_menu_row(s, "audio-output") && m.level[0].focus < m.nitems - 1) act(&m, UI_ACT_DOWN, 0);
    act(&m, UI_ACT_RIGHT, 0);                                  // audio-output: a restart row
    CHECK_EQ(ui_menu_restart_count(&m), 1);
    act(&m, UI_ACT_BACK, 0);
    CHECK_EQ(m.dialog, UI_DLG_RESTART);
    CHECK(!m.want_close);
    act(&m, UI_ACT_ANSWER, 1);                                 // Later
    CHECK(m.want_close && !m.want_restart && m.restart_later);
    ui_menu_opened(&m);
    act(&m, UI_ACT_TAB_PREV, 0);
    act(&m, UI_ACT_TAB_PREV, 0);
    act(&m, UI_ACT_TAB_PREV, 0);                               // wraps: Sound -> Graphics -> Display -> Advanced
    CHECK(!strcmp(cfg_store_table(s)->pages[ui_menu_page(&m)].id, "advanced"));
    CHECK_EQ(focused_row(&m), cfg_menu_row(s, "slot-phase"));  // Picture timing: the Pacing section, first
    // a link opens its page; Close from there asks about the waiting restart, Restart now says so
    act(&m, UI_ACT_TAB, 3);                                    // Controls: its first row is the Players link
    act(&m, UI_ACT_ACCEPT, 0);
    CHECK_EQ(m.depth, 2);
    CHECK(!strcmp(cfg_store_table(s)->pages[ui_menu_page(&m)].id, "players"));
    // a module's refusal shows the menu's own text for its code
    cfg_store_check(s, "player2", refuse_taken, NULL);
    while (focused_row(&m) != cfg_menu_row(s, "player2") && m.level[1].focus < m.nitems - 1) act(&m, UI_ACT_DOWN, 0);
    CHECK_EQ(focused_row(&m), cfg_menu_row(s, "player2"));
    CHECK(!ui_menu_set(&m, cfg_menu_row(s, "player2"), "keyboard", 1));
    CHECK(!strcmp(m.note, ui_str("ui.refused.controller-taken")));
    act(&m, UI_ACT_CLOSE, 0);
    CHECK_EQ(m.depth, 1);
    CHECK_EQ(m.dialog, UI_DLG_RESTART);
    act(&m, UI_ACT_ACCEPT, 0);                                 // Restart now (focused first)
    CHECK(m.want_close && m.want_restart);
    ui_menu_free(&m);
    cfg_store_free(s);
}

// ---- ui-menu-fit: no text of any page runs out of its place or of the window, and no help is taller than the help
// card may grow, in every language of the list, at each menu size, in small to 4K windows. A name or a value longer
// than its place is cut with an ellipsis (the help card shows it whole): those are counted in each language, and may
// not become more (FIT_CUTS). Each row is focused (so it is in view) with each of its values in turn, a choice's list
// is opened, every capability is answered yes, and a row's visibility rules are met first. The pages a link opens
// too: the players' rows, the keys, the amiibo list, About and HD rumble's page (over a fake table of every option our
// strings name); and the Upscaler's help with every engine state (over a fake upscaling back end).
// doc: docs/dev/reference/ui.md#how-to-test-it
static int has_all(void *ctx) {
    (void)ctx;
    return 1;
}

// Every recorded line and icon lies inside its clip and the window, across, give or take 1.5 pixels (glyphs and icons
// land on whole pixels). Each text that does not is told once, the first 24 of them.
static int all_fit(const UiList *l, const UiTextSeen *t, int n, const char *what) {
    static char told[24][sizeof t->text];
    static int ntold;
    int ok = 1;
    for (int i = 0; i < n; i++) {
        const UiTextSeen *r = &t[i];
        int out = r->x0 < (float)r->clip0 - 1.5f || r->x1 > (float)r->clip1 + 1.5f || r->x0 < -1.5f || r->x1 > (float)l->w + 1.5f;
        if (!out) continue;
        ok = 0;
        int known = 0;
        for (int k = 0; k < ntold; k++) known |= !strcmp(told[k], r->text);
        if (known || ntold == 24) continue;
        snprintf(told[ntold++], sizeof told[0], "%s", r->text);
        rt_say("selftest: ui-menu-fit: %s: \"%s\" runs out of its place (%.0f to %.0f px; clip %d to %d)", what, r->text,
               r->x0, r->x1, r->clip0, r->clip1);
    }
    return ok;
}

// The different texts cut with an ellipsis in one language at 1920 x 1080, medium and large.
typedef struct {
    char text[200][sizeof(((UiTextSeen *)0)->text)];
    int n;
} Cuts;

static void count_cuts(Cuts *c, const UiTextSeen *t, int n) {
    for (int i = 0; i < n; i++) {
        int known = !t[i].cut;
        for (int k = 0; k < c->n && !known; k++) known = !strcmp(c->text[k], t[i].text);
        if (!known && c->n < 200) snprintf(c->text[c->n++], sizeof c->text[0], "%s", t[i].text);
    }
}

// The row's rules met: each setting rule's row set to a value it accepts (capabilities: has_all).
static void show_row(CfgStore *s, const CfgRow *row) {
    char why[256];
    for (int k = 0; k < row->nrules; k++) {
        const CfgRule *u = &row->rules[k];
        if (u->kind != CFG_RULE_SETTING) continue;
        int other = CFG_TABLE.options[u->option].row;
        const CfgRow *o = &CFG_TABLE.rows[other];
        const char *v = u->negate ? NULL : u->values[0];
        for (int c = 0; !v && c < o->nchoices; c++) {
            int listed = 0;
            for (int j = 0; j < u->nvalues; j++) listed |= !strcmp(o->choices[c].value, u->values[j]);
            if (!listed) v = o->choices[c].value;
        }
        char number[24];
        if (!v && o->kind == CFG_KIND_SLIDER) {
            for (long long x = o->lo; x <= o->hi && !v; x += o->step) {
                snprintf(number, sizeof number, "%lld", x);
                int listed = 0;
                for (int j = 0; j < u->nvalues; j++) listed |= !strcmp(number, u->values[j]);
                if (!listed) v = number;
            }
        }
        if (v) cfg_menu_set(s, other, v, why, sizeof why);
    }
}

// The values a row is drawn with: a toggle's two, a choice's own, a slider's ends; a link as it is.
static int row_values(const CfgRow *row, const char **v, int cap) {
    static char lo[24], hi[24];
    int n = 0;
    if (row->kind == CFG_KIND_TOGGLE) v[n++] = "1", v[n++] = "0";
    else if (row->kind == CFG_KIND_PRESET)   // its levels; Custom is drawn when a row under it is changed alone
        for (int k = 0; k < row->preset->nlevels && n < cap; k++) v[n++] = row->preset->levels[k].value;
    else if (row->kind == CFG_KIND_CHOICE)
        for (int c = 0; c < row->nchoices && n < cap; c++) v[n++] = row->choices[c].value;
    else if (row->kind == CFG_KIND_SLIDER) {
        snprintf(lo, sizeof lo, "%lld", row->lo), snprintf(hi, sizeof hi, "%lld", row->hi);
        v[n++] = lo, v[n++] = hi;
    } else v[n++] = NULL;
    return n;
}

// A fake upscaling back end (ui-menu-fit draws the Upscaler's status lines with it, ui-upscale checks them): each
// engine says what g_up holds.
static GfxUpscaleStatus g_up[GFX_UPSCALER_COUNT];
static int g_up_answers;   // 1: the fake engines answer sizes (17 + engine and 9 pixels under the output)
static void fake_up_status(GfxUpscaler e, GfxUpscaleStatus *out) { *out = g_up[e]; }
static int fake_up_size(GfxUpscaler e, const char *q, uint32_t ow, uint32_t oh, uint32_t *w, uint32_t *h) {
    (void)q;
    if (!g_up_answers) return 0;
    *w = ow - 17 - (uint32_t)e, *h = oh - 9;
    return 1;
}
static const GfxUpscale FAKE_UP = {"fake", fake_up_status, fake_up_size};

static CfgStore *store_args(int argc, char **argv) {
    CfgSources src = {argc, argv, ".", no_env, NULL, NULL, NULL};
    CfgStore *s = cfg_store_new(&CFG_TABLE, &src);
    for (int k = 0; k < CFG_CAP_COUNT; k++) cfg_store_capability(s, (CfgCapability)k, has_all, NULL);
    return s;
}

static int hd_item(UiMenu *m, int index);

// The window sizes and menu sizes every page is drawn at, and what they found.
static const float FIT_ZOOM[3] = {0.867f, 1.0f, 1.333f};   // menu-size small, medium, large
static const uint32_t FIT_WIN[5][2] = {{1280, 720}, {1280, 800}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
#define FIT_CUTS 12   // the most texts a language may have cut at the medium size
typedef struct {
    UiList l;
    const char *lang;
    int draws, tall;
    Cuts cuts[2];   // at the medium size and the large
} Fit;

// The page as it is now, focused on item, drawn at every size: every line in its place, the help in its card.
static void fit_draw(Fit *f, UiMenu *m, int item, const char *what) {
    static UiTextSeen seen[400];
    char where[200];
    m->level[m->depth - 1].focus = item, m->follow = 1;
    UiViewOptions vo = {.family = "keyboard"};
    for (int zw = 0; zw < 3 * 5; zw++) {
        int z = zw / 5, w = zw % 5, n = 0;
        ui_list_begin(&f->l, FIT_WIN[w][0], FIT_WIN[w][1], FIT_ZOOM[z]);
        ui_text_record(seen, 400, &n);
        ui_view_draw(&f->l, m, &vo);
        ui_text_record(NULL, 0, NULL);
        if (z && FIT_WIN[w][0] == 1920) count_cuts(&f->cuts[z - 1], seen, n);
        snprintf(where, sizeof where, "%s, %ux%u, size %d, %s", f->lang, FIT_WIN[w][0], FIT_WIN[w][1], z, what);
        CHECK(n > 0 && n < 400);
        CHECK(all_fit(&f->l, seen, n, where));
        float room = ui_view_help_room();   // the help within the height the help card may have
        CHECK(room >= -0.5f);
        if (room < -0.5f && f->tall++ < 24)
            rt_say("selftest: ui-menu-fit: %s: the help is %.0f units taller than its card may be", where, -room);
        f->draws++;
    }
}

// A table page's rows, each focused with each of its values.
static void fit_rows(Fit *f, UiMenu *m, CfgStore *s, int page) {
    char why[256], what[160];
    for (int r = 0; r < CFG_TABLE.nrows; r++) {
        const CfgRow *row = &CFG_TABLE.rows[r];
        if (row->page != page) continue;
        show_row(s, row);
        const char *v[24];
        int nv = row_values(row, v, 24);
        for (int k = 0; k < nv; k++) {
            if (v[k]) cfg_menu_set(s, r, v[k], why, sizeof why);
            ui_menu_refresh(m, 1);
            int item = -1;
            for (int i = 0; i < m->nitems; i++)
                if (m->items[i].kind == UI_IT_ROW && m->items[i].index == r) item = i;
            if (item < 0) rt_say("selftest: ui-menu-fit: hidden row %s", row->id);
            CHECK(item >= 0);   // shown: its rules hold
            snprintf(what, sizeof what, "row %s = %s", row->id, v[k] ? v[k] : "(link)");
            fit_draw(f, m, item, what);
            if (k || row->kind == CFG_KIND_SLIDER || row->kind == CFG_KIND_TOGGLE || row->kind == CFG_KIND_LINK) continue;
            ui_menu_act(m, (UiAct){UI_ACT_ACCEPT, 0, 0}, 1);
            CHECK(m->list_open);   // its values listed, the first one's own
            snprintf(what, sizeof what, "row %s, its list", row->id);
            fit_draw(f, m, item, what);
            m->list_open = 0;
        }
        cfg_menu_restore(s, CFG_RESTORE_ALL, 0);
    }
}

// HD rumble's page over a fake table of every option our strings name (ui.hd.opt.*), each family's card, the other
// controllers' and the advanced settings shown.
static const HdOption FIT_HD_OPTS[] = {
    {"switch_bt_mode", "Bluetooth mode", "", "Detailed (5 ms)|Compatible", HD_OPT_CHOICE, 0, 1, 1, 0, 1, 0, 2, -1, 0},
    {"dualsense_haptics", "Haptics", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 2, 0, 0, -1, 0},
    {"dualsense_volume", "Strength", "", "", HD_OPT_INT, 10, 100, 5, 100, 2, 0, 0, -1, 0},
    {"xbox_enabled", "HD Rumble on Xbox", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 4, 0, 0, -1, 0},
    {"gain", "Intensity", "", "", HD_OPT_INT, 25, 1000, 5, 100, 15, 1, 0, -1, 0},
    {"low_boost", "Low boost", "", "", HD_OPT_BOOL, 0, 1, 1, 0, 15, 1, 0, -1, 0},
    {"usb_no_queue", "No queue", "", "", HD_OPT_BOOL, 0, 1, 1, 0, 1, 1, 1, -1, 0},
    {"envelope_5ms", "5 ms", "", "", HD_OPT_BOOL, 0, 1, 1, 0, 1, 1, 1, -1, 0},
    {"frequency_in_packet", "Pitch", "", "", HD_OPT_BOOL, 0, 1, 1, 0, 1, 1, 1, -1, 0},
    {"frequency_both_bands", "Pitch both", "", "", HD_OPT_BOOL, 0, 1, 1, 0, 1, 1, 1, -1, 0},
    {"crisp_notes", "Crisp", "", "", HD_OPT_BOOL, 0, 1, 1, 0, 1, 1, 1, -1, 0},
    {"usb_interval_ms", "Interval", "", "10 ms|15 ms|20 ms|30 ms", HD_OPT_CHOICE, 0, 3, 1, 0, 1, 1, 1, -1, 0},
    {"usb_auto_slow", "Slow", "", "", HD_OPT_BOOL, 0, 1, 1, 0, 1, 1, 1, -1, 0},
    {"bt_after_input", "After input", "", "", HD_OPT_BOOL, 0, 1, 1, 0, 1, 1, 2, -1, 0},
    {"bt_crisp_notes", "Crisp BT", "", "", HD_OPT_BOOL, 0, 1, 1, 0, 1, 1, 2, -1, 0},
    {"dualsense_crisp_notes", "Crisp DS", "", "", HD_OPT_BOOL, 0, 1, 1, 0, 2, 1, 0, -1, 0},
    {"xbox_mode", "Mode", "", "RenHDrum|Direct", HD_OPT_CHOICE, 0, 1, 1, 0, 4, 1, 0, -1, 0},
    {"xbox_strength", "Motor strength", "", "", HD_OPT_INT, 0, 200, 5, 100, 4, 1, 0, -1, 0},
    {"xbox_detail", "Detail", "", "", HD_OPT_INT, 0, 100, 5, 50, 4, 1, 0, -1, 0},
    {"xbox_accents", "Accents", "", "", HD_OPT_INT, 0, 100, 5, 50, 4, 1, 0, -1, 0},
    {"xbox_trigger_mix", "Trigger mix", "", "", HD_OPT_INT, 0, 100, 5, 50, 4, 1, 0, -1, 0},
};
#define FIT_HD_N ((int)(sizeof FIT_HD_OPTS / sizeof *FIT_HD_OPTS))
static int g_fit_hd[FIT_HD_N];
static int fh_index(const char *key) {
    for (int i = 0; i < FIT_HD_N; i++)
        if (!strcmp(FIT_HD_OPTS[i].key, key)) return i;
    return -1;
}
static int fh_count(void *ctx) { (void)ctx; return FIT_HD_N; }
static int fh_at(void *ctx, int i, HdOption *o) { (void)ctx; return i >= 0 && i < FIT_HD_N ? (*o = FIT_HD_OPTS[i], 1) : 0; }
static int fh_get(void *ctx, const char *k, int *v) { (void)ctx; int i = fh_index(k); return i >= 0 ? (*v = g_fit_hd[i], 1) : 0; }
static int fh_set(void *ctx, const char *k, int v) { (void)ctx; int i = fh_index(k); return i >= 0 ? (g_fit_hd[i] = v, 1) : 0; }
static void fh_reset(void *ctx) { (void)ctx; for (int i = 0; i < FIT_HD_N; i++) g_fit_hd[i] = FIT_HD_OPTS[i].def; }
static void fh_status(void *ctx, char *out, size_t cap) { (void)ctx, snprintf(out, cap, "-"); }

// A page a link opens, item by item: HD rumble's options with each value (a toggle's two, a choice's own, a number's
// ends), with the other controllers and the advanced settings shown.
static void fit_items(Fit *f, UiMenu *m, const char *page) {
    char what[160];
    int drawn[FIT_HD_N] = {0}, options = 0;
    if (ui_menu_page_kind(m) == UI_PAGE_HD)
        for (int show = UI_HD_OTHERS; show >= UI_HD_ADVANCED; show--) {
            m->level[m->depth - 1].focus = hd_item(m, show);
            if (m->level[m->depth - 1].focus >= 0) ui_menu_act(m, (UiAct){UI_ACT_ACCEPT, 0, 0}, 0);
            ui_menu_refresh(m, 1);
        }
    for (int i = 0; i < m->nitems; i++) {
        if (!ui_menu_focusable(m, i) && i) continue;   // the first is drawn anyway: a page of facts only
        HdOption o;
        int k = m->items[i].index, opt = m->items[i].kind == UI_IT_HD && k >= 0 && pad_hd_page_option(k, &o);
        int lo = opt ? o.min : 0, hi = opt ? (o.kind == HD_OPT_INT ? o.min + 1 : o.max) : 0, at = opt ? fh_index(o.key) : -1;
        for (int v = lo; v <= hi; v++) {
            if (at >= 0) g_fit_hd[at] = o.kind == HD_OPT_INT && v > lo ? o.max : v;
            ui_menu_refresh(m, 1);
            snprintf(what, sizeof what, "page %s, item %d%s", page, i, opt ? " (a value of it)" : "");
            fit_draw(f, m, ui_menu_focusable(m, i) ? i : -1, what);
        }
        if (at >= 0) g_fit_hd[at] = o.def;
        if (at >= 0) options += !drawn[at]++;
    }
    if (ui_menu_page_kind(m) == UI_PAGE_HD) CHECK_EQ(options, FIT_HD_N);   // every option drawn
}

// The Upscaler's help over the fake back end (ui.md#the-upscaling-rows): every state and reason of each engine, with
// each engine in turn this run's (so a ready one says it waits and a refused one adds the fallback sentence), the
// longest help of the Graphics tab. Without it the fit only sees the null back end's "not checked" lines.
static const GfxUpscaleStatus FIT_UP[][GFX_UPSCALER_COUNT] = {
    {{.state = GFX_UPSCALE_CHECKING}, {.state = GFX_UPSCALE_CHECKING}},
    {{.state = GFX_UPSCALE_READY, .model = 'k'}, {.state = GFX_UPSCALE_READY, .version = "FSR 4.0.2"}},
    {{.state = GFX_UPSCALE_READY, .drawing = 1}, {.state = GFX_UPSCALE_READY, .drawing = 1, .version = "FSR 3.1.6"}},
    {{.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_NOT_INSTALLED},
     {.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_NOT_INSTALLED}},
    {{.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_FILES},
     {.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_DRIVER}},
    {{.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_DRIVER},
     {.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_FILES}},
    {{.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_SYSTEM},
     {.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_OTHER}},
    {{.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_GPU}, {.state = GFX_UPSCALE_UNCHECKED}},
};

static void fit_upscale(Fit *f) {
    char what[160];
    gfx_upscale_set(&FAKE_UP);
    for (int e = 0; e < GFX_UPSCALER_COUNT; e++) {
        char *argv[] = {"mtf-recomp", "--upscaler", e == GFX_UPSCALER_DLSS ? "dlss" : e == GFX_UPSCALER_FSR ? "fsr" : "xess"};
        CfgStore *s = store_args(3, argv);
        UiMenu m = {0};
        ui_menu_init(&m, s);
        int row = cfg_menu_row(s, "upscaler"), tab = -1, item = -1;
        for (int t = 0; t < m.ntabs; t++)
            if (m.tabs[t] == CFG_TABLE.rows[row].page) tab = t;
        CHECK(tab >= 0);
        if (tab >= 0) ui_menu_act(&m, (UiAct){UI_ACT_TAB, tab, 0}, 0);
        ui_menu_refresh(&m, 1);
        for (int i = 0; i < m.nitems; i++)
            if (m.items[i].kind == UI_IT_ROW && m.items[i].index == row) item = i;
        CHECK(item >= 0);
        for (int k = 0; item >= 0 && k < (int)(sizeof FIT_UP / sizeof *FIT_UP); k++) {
            memcpy(g_up, FIT_UP[k], sizeof g_up);
            g_up[2] = g_up[0];
            if (g_up[2].state == GFX_UPSCALE_READY) strcpy(g_up[2].version, "XeSS 2.0.2");
            snprintf(what, sizeof what, "row upscaler, %s this run's, engine states %d", argv[2], k);
            fit_draw(f, &m, item, what);
        }
        ui_menu_free(&m);
        cfg_store_free(s);
    }
    memset(g_up, 0, sizeof g_up);
    gfx_upscale_set(NULL);
}

static void t_menu_fit(Cpu *c) {
    (void)c;
    char why[256], was[16];
    st_golden_fonts();
    int fonts = ui_fonts_open(why, sizeof why);
    if (!fonts) rt_say("selftest: ui-menu-fit: %s", why);
    CHECK(fonts);
    if (!fonts) return;
    snprintf(was, sizeof was, "%s", ui_strings_code());
    const char *const *languages;
    int nlangs = ui_strings_languages(&languages);
    fh_reset(NULL);
    pad_hd_page_start(&(HdOptionsSource){.count = fh_count, .at = fh_at, .get = fh_get, .set = fh_set,
                                         .reset = fh_reset, .status = fh_status, .version = 0x000800});
    static Fit f;
    memset(&f, 0, sizeof f);
    for (int g = 0; g < nlangs; g++) {
        f.cuts[0].n = f.cuts[1].n = 0;
        f.lang = languages[g];
        ui_strings_language(languages[g]), ui_fonts_prefer(ui_strings_face());
        for (unsigned value = 0; value <= 100; value += 50) {
            ui_list_begin(&f.l, 1280, 720, 1.0f);
            CHECK(ui_view_preparing(&f.l, value) > 20.0f);
        }
        CfgStore *s = fresh_store();
        for (int k = 0; k < CFG_CAP_COUNT; k++) cfg_store_capability(s, (CfgCapability)k, has_all, NULL);
        UiMenu m = {0};
        ui_menu_init(&m, s);
        CHECK_EQ(m.ntabs, 7);   // Display, Graphics, Sound, Controls, Game, Interface, Advanced
        for (int t = 0; t < m.ntabs; t++) {
            ui_menu_act(&m, (UiAct){UI_ACT_TAB, t, 0}, 0);
            fit_rows(&f, &m, s, m.tabs[t]);
        }
        // the pages a link opens (as the link would: its own level over the first tab)
        for (int p = 0; p < CFG_TABLE.npages; p++) {
            int tab = 0;
            for (int t = 0; t < m.ntabs; t++) tab |= m.tabs[t] == p;
            if (tab) continue;
            ui_menu_act(&m, (UiAct){UI_ACT_TAB, 0, 0}, 0);
            m.level[m.depth++] = (UiLevel){p, -1, 0};
            ui_menu_refresh(&m, 1);
            if (ui_menu_page_kind(&m) == UI_PAGE_TABLE) fit_rows(&f, &m, s, p);
            else fit_items(&f, &m, CFG_TABLE.pages[p].id);
            m.depth--;
            ui_menu_refresh(&m, 1);
        }
        ui_menu_free(&m);
        cfg_store_free(s);
        fit_upscale(&f);
        for (int z = 0; z < 2; z++) {
            rt_log("selftest: ui-menu-fit: %s: %d texts cut with an ellipsis at the %s size", f.lang, f.cuts[z].n,
                   z ? "large" : "medium");
            for (int k = 0; k < f.cuts[z].n; k++) rt_log("selftest: ui-menu-fit: %s %d: \"%s\"", f.lang, z, f.cuts[z].text[k]);
        }
        if (f.cuts[0].n > FIT_CUTS) rt_say("selftest: ui-menu-fit: %s: %d texts are cut (the log lists them)", f.lang, f.cuts[0].n);
        CHECK(f.cuts[0].n <= FIT_CUTS);
    }
    pad_hd_page_stop();
    rt_log("selftest: ui-menu-fit: %d drawings checked", f.draws);
    ui_list_free(&f.l);
    ui_strings_language(was), ui_fonts_prefer(ui_strings_face());
}

// ---- ui-glyphs: every character of every text of every language, and its capital (the menu draws section titles,
// tabs and prompts in capitals), is drawn by a font of the shipped set with the menu set to that language; a CJK
// character (from U+2E80) by the language's own first font, so a Japanese text never shows a Chinese form of a kanji
// nor a Traditional Chinese one a Japanese form. The other languages' own names (language.*, shown in the language
// row of every menu) need only some font. A language whose characters no shipped font has is not offered until its
// font is in the set. doc: docs/dev/reference/settings.md#languages
static void t_glyphs(Cpu *c) {
    (void)c;
    char why[256], was[16];
    st_golden_fonts();
    int fonts = ui_fonts_open(why, sizeof why);
    if (!fonts) rt_say("selftest: ui-glyphs: %s", why);
    CHECK(fonts);
    if (!fonts) return;
    snprintf(was, sizeof was, "%s", ui_strings_code());
    // the check sees what it is for: a code point no font has, Hangul outside the standard font, and 们 (simplified
    // only) outside the traditional one, so it comes from another font with Traditional Chinese first
    CHECK(ui_font_face_of(UI_FONT_STANDARD, 0x10fffd) < 0);
    CHECK(ui_font_face_of(UI_FONT_STANDARD, 0xd55c) != UI_FACE_STANDARD);
    ui_fonts_prefer(UI_FACE_TC);
    CHECK(ui_font_face_of(UI_FONT_STANDARD, 0x4eec) >= 0 && ui_font_face_of(UI_FONT_STANDARD, 0x4eec) != UI_FACE_TC);
    CHECK_EQ(ui_font_face_of(UI_FONT_STANDARD, 0x9ad4), UI_FACE_TC);   // 體
    const char *const *langs, *const *keys;
    int nlangs = ui_strings_languages(&langs), nkeys = ui_strings_keys(&keys), told = 0, chars = 0;
    for (int g = 0; g < nlangs; g++) {
        ui_strings_language(langs[g]);
        UiFace own = ui_strings_face();
        ui_fonts_prefer(own);
        const UiGlyph *dots = ui_glyph(UI_FONT_STANDARD, 0x2026, 40, UI_REGULAR);
        UiFace expected = own == UI_FACE_STANDARD && strcmp(langs[g], "ja") ? UI_FACE_SC_EXT : own;
        CHECK(dots && dots->face == expected);
        CHECK(dots && (expected == UI_FACE_SC_EXT ? dots->oy > -8 : dots->oy < -12));
        // the menu's own face draws the Latin letters and digits, but in Russian, whose words it cannot write
        UiFace menu = strcmp(langs[g], "ru") ? UI_FACE_MENU : UI_FACE_STANDARD;
        CHECK_EQ(ui_font_face_of(UI_FONT_MENU, 'a'), menu);
        CHECK_EQ(ui_font_face_of(UI_FONT_MENU, '7'), menu);
        CHECK_EQ(ui_glyph(UI_FONT_MENU, 'a', 40, UI_BOLD)->face, menu == UI_FACE_MENU ? UI_FACE_MENU_BOLD : menu);
        CHECK_EQ(ui_font_face_of(UI_FONT_DISPLAY, 'M'), UI_FACE_DISPLAY);
        int before = told;
        for (int k = 0; k < nkeys; k++) {
            const char *s = ui_strings_text(g, k);
            int name = !strncmp(keys[k], "language.", 9);
            for (uint32_t cp; (cp = ui_utf8_next(&s));) {
                for (int up = 0; up < 2; up++) {
                    uint32_t x = up ? ui_upper(cp) : cp;
                    int face = ui_font_face_of(UI_FONT_STANDARD, x), bad = face < 0 || (x >= 0x2e80 && !name && face != (int)own);
                    chars++;
                    // the accented Latin letters come from the face of the plain ones: no word mixes two
                    if (x >= 0xc0 && x < 0x250 && ui_font_face_of(UI_FONT_MENU, x) != (int)menu && told++ < 24)
                        rt_say("selftest: ui-glyphs: %s: %s: U+%04X is not in the menu's face", langs[g], keys[k], (unsigned)x);
                    if (bad && told++ < 24)
                        rt_say("selftest: ui-glyphs: %s: %s: U+%04X %s", langs[g], keys[k], (unsigned)x,
                               face < 0 ? "is in no font of the set" : "comes from another language's font");
                }
            }
        }
        CHECK_EQ(told, before);   // every character of the language found
    }
    rt_log("selftest: ui-glyphs: %d characters of %d languages found", chars, nlangs);
    ui_strings_language(was), ui_fonts_prefer(ui_strings_face());
}

// ---- ui-wrap: where a paragraph breaks (ui.md#text). Latin at spaces; Japanese and Chinese between characters, but
// never before 。、」ー or a small kana nor after 「; a word of Latin letters inside them kept whole with the mark
// after it; Korean at the spaces between its words. Each width is measured from the text itself, so the breaks do not
// depend on the fonts' advances.
static void wrap_case(const UiList *l, const UiStyle *st, const char *text, float width, const char *const *want,
                      int nwant) {
    UiTextLine got[8];
    int n = ui_text_lines(l, width, text, st, got, 8), same = n == nwant;
    for (int i = 0; same && i < n; i++)
        same = got[i].len == strlen(want[i]) && !memcmp(text + got[i].start, want[i], got[i].len);
    CHECK(same);
    if (same) return;
    rt_say("selftest: ui-wrap: \"%s\" at %.1f made %d lines:", text, width, n);
    for (int i = 0; i < n && i < 8; i++) rt_say("selftest: ui-wrap:   \"%.*s\"", (int)got[i].len, text + got[i].start);
}

static void t_wrap(Cpu *c) {
    (void)c;
    char why[256], was[16];
    st_golden_fonts();
    int fonts = ui_fonts_open(why, sizeof why);
    if (!fonts) rt_say("selftest: ui-wrap: %s", why);
    CHECK(fonts);
    if (!fonts) return;
    snprintf(was, sizeof was, "%s", ui_strings_code());
    UiList l = {0};
    ui_list_begin(&l, 1920, 1080, 1.0f);
    UiStyle st = {20, UI_REGULAR, 0, 0, 0xffffffffu};
    ui_fonts_prefer(UI_FACE_STANDARD);
    float a = ui_text_width(&l, "あ", &st);   // a CJK character's advance: a full em
    wrap_case(&l, &st, "one two three", ui_text_width(&l, "one two", &st) + 1, (const char *[]){"one two", "three"}, 2);
    // the stop would start line 2 after five characters: お goes down with it
    wrap_case(&l, &st, "あいうえお。かきくけこ", a * 5.5f, (const char *[]){"あいうえ", "お。かきく", "けこ"}, 3);
    // 「 would end line 1: it goes down with か; 」 stays with け
    wrap_case(&l, &st, "あいうえ「かきくけ」", a * 5.5f, (const char *[]){"あいうえ", "「かきく", "け」"}, 3);
    // ャ, ッ and ー never start a line
    wrap_case(&l, &st, "あいうえおシャッター", a * 5.5f, (const char *[]){"あいうえお", "シャッター"}, 2);
    wrap_case(&l, &st, "あいうえおシャッター", a * 8.5f, (const char *[]){"あいうえおシャッ", "ター"}, 2);
    // a Latin word between CJK characters stays whole, with the stop after it
    float w = ui_text_width(&l, "使用DLSS。", &st) + 1;
    wrap_case(&l, &st, "画面使用DLSS。下一", w, (const char *[]){"画面使用", "DLSS。下一"}, 2);
    ui_fonts_prefer(UI_FACE_KO);
    w = ui_text_width(&l, "가나다 라마", &st) + 1;
    wrap_case(&l, &st, "가나다 라마바사 아자", w, (const char *[]){"가나다", "라마바사", "아자"}, 3);
    ui_list_free(&l);
    ui_strings_language(was), ui_fonts_prefer(ui_strings_face());
}

// ---- a preset row in the menu (plano-23 stage 5), on a made-up table: left and right step through its levels, a row
// under it changed alone makes it Custom (then right goes back to the first level), X restores its rows; the rows
// under it are drawn indented by UI_UNDER_INDENT. doc: docs/dev/reference/ui.md#the-menu
static const CfgOption PM_OPTIONS[] = {{"pm-detail", "PM_DETAIL", CFG_STR, "mid", 0, 0, "detail", 1, 0, NULL},
                                       {"pm-filter", "PM_FILTER", CFG_BOOL, "1", 0, 1, "filter", 2, 0, NULL}};
static const CfgChoice PM_DETAIL[] = {{"low", "pm.d.low", NULL, 0}, {"mid", "pm.d.mid", NULL, 0},
                                      {"high", "pm.d.high", NULL, 0}};
static const CfgChoice PM_TOGGLE[] = {{"1", "value.on", NULL, 0}, {"0", "value.off", NULL, 0}};
static const int PM_MEMBERS[] = {1, 2};
static const char *const PM_LOW[] = {"low", "0"}, *const PM_NORMAL[] = {"mid", "1"}, *const PM_HIGH[] = {"high", "1"};
static const CfgLevel PM_LEVELS[] = {{"low", "pm.low", "pm.low.help", PM_LOW},
                                     {"normal", "pm.normal", "pm.normal.help", PM_NORMAL},
                                     {"high", "pm.high", "pm.high.help", PM_HIGH}};
static const CfgPreset PM_PRESET = {PM_MEMBERS, 2, PM_LEVELS, 3, "pm.custom", "pm.custom.help"};
static const CfgRow PM_ROWS[] = {
    {.id = "pm-look", .option = -1, .kind = CFG_KIND_PRESET, .applies = CFG_APPLIES_RESTART, .list = -1,
     .opens = -1, .label = "pm.look", .help = "pm.look.help", .preset = &PM_PRESET},
    {.id = "pm-detail", .option = 0, .order = 1, .kind = CFG_KIND_CHOICE, .applies = CFG_APPLIES_RESTART,
     .choices = PM_DETAIL, .nchoices = 3, .list = -1, .opens = -1, .label = "pm.detail", .help = "pm.detail.help",
     .flags = CFG_ROW_STRICT | CFG_ROW_UNDER},
    {.id = "pm-filter", .option = 1, .order = 2, .kind = CFG_KIND_TOGGLE, .applies = CFG_APPLIES_LIVE,
     .choices = PM_TOGGLE, .nchoices = 2, .list = -1, .opens = -1, .label = "pm.filter", .help = "pm.filter.help",
     .flags = CFG_ROW_UNDER},
};
static const CfgPage PM_PAGES[] = {{"pm", "pm.page", NULL, CFG_PAGE_TAB}};
static const CfgSection PM_SECTIONS[] = {{"q", "pm.section", 0}};
static const CfgTable PM = {PM_OPTIONS, 2, PM_ROWS, 3, PM_PAGES, 1, PM_SECTIONS, 1, NULL, 0};

// The x where the recorded text t starts; -1 when it was not drawn.
static float drawn_at(const UiTextSeen *seen, int n, const char *t) {
    for (int i = 0; i < n; i++)
        if (!strcmp(seen[i].text, t)) return seen[i].x0;
    return -1;
}

static void t_menu_preset(Cpu *c) {
    (void)c;
    char why[256], text[96];
    ui_strings_language("en");
    char *argv[] = {"mtf-recomp"};
    CfgSources src = {1, argv, ".", no_env, NULL, NULL, NULL};
    CfgStore *s = cfg_store_new(&PM, &src);
    UiMenu m = {0};
    ui_menu_init(&m, s);
    ui_menu_refresh(&m, 1);
    CHECK_EQ(focused_row(&m), 0);
    ui_menu_value_text(&m, 0, text, sizeof text);
    CHECK(!strcmp(text, "pm.normal"));   // its rows' defaults: the level normal (an unknown key shows as itself)
    ui_menu_default_text(&m, 0, text, sizeof text);
    CHECK(!strcmp(text, "pm.normal"));
    char help[256];
    ui_menu_value_help(&m, 0, help, sizeof help);
    CHECK(!strcmp(help, "pm.normal.help"));
    act(&m, UI_ACT_RIGHT, 0);
    CHECK(!strcmp(value_of(s, "pm-look"), "high") && !strcmp(value_of(s, "pm-detail"), "high"));
    CHECK_EQ(ui_menu_restart_count(&m), 1);   // detail's change waits
    act(&m, UI_ACT_RIGHT, 0);                 // wraps to the first level
    CHECK(!strcmp(value_of(s, "pm-look"), "low") && !strcmp(value_of(s, "pm-filter"), "0"));
    act(&m, UI_ACT_LEFT, 0);
    CHECK(!strcmp(value_of(s, "pm-look"), "high"));
    act(&m, UI_ACT_DOWN, 0);                  // detail, under it
    CHECK_EQ(focused_row(&m), 1);
    act(&m, UI_ACT_LEFT, 0);                  // high -> mid: filter on, detail mid is normal; -> low with filter on
    act(&m, UI_ACT_LEFT, 0);
    CHECK(!strcmp(value_of(s, "pm-detail"), "low") && !strcmp(value_of(s, "pm-look"), CFG_PRESET_CUSTOM));
    ui_menu_value_text(&m, 0, text, sizeof text);
    ui_menu_value_help(&m, 0, help, sizeof help);
    CHECK(!strcmp(text, "pm.custom") && !strcmp(help, "pm.custom.help"));
    act(&m, UI_ACT_UP, 0);
    act(&m, UI_ACT_RIGHT, 0);                 // from Custom (the last value) to the first level
    CHECK(!strcmp(value_of(s, "pm-look"), "low"));
    act(&m, UI_ACT_DEFAULT, 0);               // X on the preset: its rows' defaults
    CHECK(!strcmp(value_of(s, "pm-look"), "normal") && !strcmp(value_of(s, "pm-detail"), "mid"));
    CHECK(!strcmp(value_of(s, "pm-filter"), "1"));
    CHECK_EQ(cfg_menu_set(s, 0, CFG_PRESET_CUSTOM, why, sizeof why), CFG_SET_SAME);
    // drawn: the rows under it start UI_UNDER_INDENT further right than its own label (all at their defaults: no dot)
    st_golden_fonts();
    int fonts = ui_fonts_open(why, sizeof why);
    CHECK(fonts);
    if (fonts) {
        static UiTextSeen seen[200];
        UiViewOptions vo = {.family = "keyboard"};
        UiList l = {0};
        int n = 0;
        ui_list_begin(&l, 1920, 1080, 1.0f);
        ui_text_record(seen, 200, &n);
        ui_view_draw(&l, &m, &vo);
        ui_text_record(NULL, 0, NULL);
        float look = drawn_at(seen, n, "pm.look"), detail = drawn_at(seen, n, "pm.detail");
        float filter = drawn_at(seen, n, "pm.filter");
        CHECK(look > 0 && detail > 0 && filter > 0);
        CHECK(fabsf(detail - look - UI_UNDER_INDENT) < 0.5f && fabsf(filter - detail) < 0.5f);
        ui_list_free(&l);
    }
    ui_menu_free(&m);
    cfg_store_free(s);
}

// ---- the controls: what each key, button and click becomes
static int acts_of(UiInput *in, UiMenu *m, UiDevices *d, uint64_t t, UiAct *out) {
    return ui_input_frame(in, m, d, t, out, 16);
}

// ---- HD rumble's page (ui_hd.c) over a fake RenHDrum option table (no DLL), no controller in use: its items, the
// switches that show the other controllers' and the advanced rows, the DualSense's haptics switch, a change
// through the page's queue, the status line and the texts in both languages
static const HdOption UI_HD_OPTS[] = {
    {"enable_hd_rumble", "HD Rumble", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 15, 0, 0, -1, 0},
    {"dualsense_haptics", "Haptics", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 2, 0, 0, -1, 0},
    {"dualsense_hd_haptics", "HD Haptics+", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 2, 0, 0, 1, 0},
    {"dualsense_volume", "Strength", "", "", HD_OPT_INT, 10, 100, 5, 100, 2, 0, 0, 1, 0},
    {"xbox_enabled", "HD Rumble on Xbox", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 4, 0, 0, -1, 0},
    {"gain", "Intensity", "", "", HD_OPT_INT, 25, 1000, 5, 100, 15, 1, 0, -1, 0},
    {"trigger_strength", "Trigger strength", "", "", HD_OPT_INT, 0, 125, 25, 100, 2 | 4 | 32, 0, 0, -1, 0},
    {"future_row", "A row a newer core adds", "Its help.", "", HD_OPT_BOOL, 0, 1, 1, 0, 2, 0, 0, -1, 0},
};
#define UI_HD_N ((int)(sizeof UI_HD_OPTS / sizeof *UI_HD_OPTS))
static int g_ui_hd[UI_HD_N];
static int uh_index(const char *key) {
    for (int i = 0; i < UI_HD_N; i++)
        if (!strcmp(UI_HD_OPTS[i].key, key)) return i;
    return -1;
}
static int uh_count(void *ctx) { (void)ctx; return UI_HD_N; }
static int uh_at(void *ctx, int i, HdOption *o) { (void)ctx; return i >= 0 && i < UI_HD_N ? (*o = UI_HD_OPTS[i], 1) : 0; }
static int uh_get(void *ctx, const char *k, int *v) { (void)ctx; int i = uh_index(k); return i >= 0 ? (*v = g_ui_hd[i], 1) : 0; }
static int uh_set(void *ctx, const char *k, int v) { (void)ctx; int i = uh_index(k); return i >= 0 ? (g_ui_hd[i] = v, 1) : 0; }
static void uh_reset(void *ctx) { (void)ctx; for (int i = 0; i < UI_HD_N; i++) g_ui_hd[i] = UI_HD_OPTS[i].def; }
static void uh_status(void *ctx, char *out, size_t cap) { (void)ctx, snprintf(out, cap, "No controller HD Rumble supports: normal rumble"); }

static int hd_item(UiMenu *m, int index) {   // the item showing HD index, -1 none
    for (int i = 0; i < m->nitems; i++)
        if (m->items[i].kind == UI_IT_HD && m->items[i].index == index) return i;
    return -1;
}

static void t_hd_page(Cpu *c) {
    (void)c;
    ui_strings_language("en");
    uh_reset(NULL);
    pad_hd_page_start(&(HdOptionsSource){.count = uh_count, .at = uh_at, .get = uh_get, .set = uh_set,
                                         .reset = uh_reset, .status = uh_status, .version = 0x000901,
                                         .fresh = 1});
    CfgStore *s = fresh_store();
    UiMenu m = {0};
    ui_menu_init(&m, s);
    int haptics = pad_hd_page_index("dualsense_haptics");
    int plus = pad_hd_page_index("dualsense_hd_haptics"), strength = pad_hd_page_index("trigger_strength");
    CHECK(haptics >= 0 && plus >= 0 && strength >= 0);
    CHECK(!g_ui_hd[uh_index("dualsense_hd_haptics")] && !ui_hd_changed(plus));   // this game's default: off
    int page = -1;
    for (int p = 0; p < CFG_TABLE.npages; p++)
        if (!strcmp(CFG_TABLE.pages[p].id, "hd-rumble")) page = p;
    CHECK(page >= 0);
    m.level[m.depth++] = (UiLevel){page, -1, 0};   // as its link opens it (the link needs RenHDrum's library up)
    ui_menu_refresh(&m, 1);
    CHECK_EQ(ui_menu_page_kind(&m), UI_PAGE_HD);
    // no controller in use: the status, the test, the card's title, the two switches, the credit
    CHECK(m.items[0].kind == UI_IT_HD && m.items[0].index == UI_HD_STATUS && !ui_menu_focusable(&m, 0));
    CHECK(m.level[m.depth - 1].focus == hd_item(&m, UI_HD_TEST));
    CHECK(hd_item(&m, haptics) < 0 && hd_item(&m, UI_HD_RESET) < 0);
    char label[160], value[256];
    ui_hd_texts(&m, UI_HD_STATUS, label, sizeof label, value, sizeof value);
    CHECK(!strcmp(value, "Player 1's controller cannot play HD rumble: ordinary rumble"));   // the bridge's line, ours
    ui_hd_texts(&m, UI_HD_CREDIT, label, sizeof label, value, sizeof value);
    CHECK(!strcmp(label, "Powered by RenHDrum 0.9.1"));
    // the other controllers: the DualSense's card with Haptics and Strength, the Xbox
    // card; a row our strings do not know shows the core's English
    act(&m, UI_ACT_DOWN, 0);
    CHECK(m.items[m.level[m.depth - 1].focus].index == UI_HD_OTHERS);   // past the empty card's title, nothing to close
    act(&m, UI_ACT_ACCEPT, 0);
    // a card closed hides its own rows, not the page's below it
    int last = -1, below = hd_item(&m, UI_HD_ADVANCED);
    for (int i = 0; i < below; i++)
        if (ui_menu_is_head(m.items[i])) last = i;
    CHECK(last >= 0 && m.item_head[below - 1] == last && m.item_head[below] == -1);
    int id = ui_menu_head_id(m.items[last]);
    m.closed[id] = 1;
    CHECK(!ui_menu_focusable(&m, below - 1) && ui_menu_focusable(&m, below));
    m.closed[id] = 0;
    int type = hd_item(&m, haptics), vol = hd_item(&m, pad_hd_page_index("dualsense_volume"));
    CHECK(type >= 0 && vol > type);
    CHECK(hd_item(&m, pad_hd_page_index("xbox_enabled")) >= 0 && hd_item(&m, pad_hd_page_index("gain")) < 0);
    CHECK(ui_hd_texts(&m, haptics, label, sizeof label, value, sizeof value) && !strcmp(value, ui_str("value.on")));
    ui_hd_texts(&m, pad_hd_page_index("future_row"), label, sizeof label, value, sizeof value);
    CHECK(!strcmp(label, "A row a newer core adds"));
    // HD Haptics+ is offered, off; the triggers' strength shows once it is on
    CHECK(hd_item(&m, plus) >= 0 && hd_item(&m, strength) < 0);
    m.level[m.depth - 1].focus = hd_item(&m, plus);
    act(&m, UI_ACT_RIGHT, 0);
    pad_hd_page_pump(0);
    ui_menu_refresh(&m, 1);
    CHECK(g_ui_hd[uh_index("dualsense_hd_haptics")] == 1 && hd_item(&m, strength) >= 0 && ui_hd_changed(plus));
    // Disabling haptics hides its strength control and the whole chain under it: HD Haptics+, still on, and the
    // triggers' strength. X restores haptics on the next gamepad round.
    m.level[m.depth - 1].focus = hd_item(&m, haptics);
    act(&m, UI_ACT_RIGHT, 0);
    pad_hd_page_pump(1);
    ui_menu_refresh(&m, 1);
    CHECK(g_ui_hd[uh_index("dualsense_haptics")] == 0 && g_ui_hd[uh_index("dualsense_hd_haptics")] == 1);
    CHECK(hd_item(&m, plus) < 0 && hd_item(&m, strength) < 0);
    CHECK(hd_item(&m, pad_hd_page_index("dualsense_volume")) < 0 && ui_hd_changed(haptics));
    m.level[m.depth - 1].focus = hd_item(&m, haptics);
    act(&m, UI_ACT_DEFAULT, 0);
    pad_hd_page_pump(2);
    ui_menu_refresh(&m, 1);
    CHECK(g_ui_hd[uh_index("dualsense_haptics")] == 1 && !ui_hd_changed(haptics));
    // the advanced rows (Intensity, for every controller) and the reset, which says Custom while one is changed
    m.level[m.depth - 1].focus = hd_item(&m, UI_HD_ADVANCED);
    act(&m, UI_ACT_ACCEPT, 0);
    int gain = pad_hd_page_index("gain");
    CHECK(hd_item(&m, gain) >= 0 && hd_item(&m, UI_HD_RESET) >= 0);
    m.level[m.depth - 1].focus = hd_item(&m, gain);
    act(&m, UI_ACT_RIGHT, 0);
    pad_hd_page_pump(3);
    CHECK_EQ(g_ui_hd[uh_index("gain")], 105);
    ui_hd_texts(&m, UI_HD_RESET, label, sizeof label, value, sizeof value);
    CHECK(!strcmp(value, "Custom"));
    m.level[m.depth - 1].focus = hd_item(&m, UI_HD_RESET);
    act(&m, UI_ACT_ACCEPT, 0);
    pad_hd_page_pump(4);
    ui_hd_texts(&m, UI_HD_RESET, label, sizeof label, value, sizeof value);
    CHECK(!strcmp(value, "Recommended") && g_ui_hd[uh_index("gain")] == 100 && !g_ui_hd[uh_index("dualsense_hd_haptics")]);
    // in Brazilian Portuguese
    ui_strings_language("pt-BR");
    ui_hd_texts(&m, haptics, label, sizeof label, value, sizeof value);
    CHECK(!strcmp(label, ui_str("ui.hd.opt.dualsense_haptics")));
    ui_hd_texts(&m, gain, label, sizeof label, value, sizeof value);
    CHECK(!strcmp(label, "Intensidade") && !strcmp(value, "100 %"));
    ui_strings_language("en");
    pad_hd_page_stop();
    ui_menu_free(&m);
    cfg_store_free(s);
}

static void t_input(Cpu *c) {
    (void)c;
    UiMenu m = {0};
    UiInput in = {0};
    UiDevices d = {0};
    UiAct a[16];
    ui_input_reset(&in, &d);
    d.key[PLAT_KEY_ENTER] = 1;
    CHECK_EQ(acts_of(&in, &m, &d, 0, a), 1);
    CHECK_EQ(a[0].kind, UI_ACT_ACCEPT);
    CHECK_EQ(acts_of(&in, &m, &d, 1, a), 0);                    // held: once
    d.key[PLAT_KEY_ENTER] = 0, d.key[PLAT_KEY_ESCAPE] = 1;
    CHECK(acts_of(&in, &m, &d, 2, a) == 1 && a[0].kind == UI_ACT_BACK);
    d.key[PLAT_KEY_ESCAPE] = 0, d.key[PLAT_KEY_F1] = 1;
    CHECK(acts_of(&in, &m, &d, 3, a) == 1 && a[0].kind == UI_ACT_CLOSE);
    d.key[PLAT_KEY_F1] = 0, d.key[PLAT_KEY_LSHIFT] = 1, d.key[PLAT_KEY_TAB] = 1;
    CHECK(acts_of(&in, &m, &d, 4, a) == 1 && a[0].kind == UI_ACT_TAB_PREV);
    d.key[PLAT_KEY_LSHIFT] = d.key[PLAT_KEY_TAB] = 0, d.key[PLAT_KEY_E] = 1;
    CHECK(acts_of(&in, &m, &d, 5, a) == 1 && a[0].kind == UI_ACT_TAB_NEXT);
    d.key[PLAT_KEY_E] = 0, d.key[PLAT_KEY_BACKSPACE] = 1;
    CHECK(acts_of(&in, &m, &d, 6, a) == 1 && a[0].kind == UI_ACT_DEFAULT);
    d.key[PLAT_KEY_BACKSPACE] = 0;
    CHECK_EQ(in.used, UI_USED_KEYBOARD);
    // the keyboard's own controller presses the button of the same key: one action, the key's
    static const struct { PlatKey key; uint64_t button; UiActKind act; } TWICE[] = {
        {PLAT_KEY_ENTER, PAD_A, UI_ACT_ACCEPT}, {PLAT_KEY_BACKSPACE, PAD_B, UI_ACT_DEFAULT},
        {PLAT_KEY_Q, PAD_L, UI_ACT_TAB_PREV}, {PLAT_KEY_E, PAD_ZL, UI_ACT_TAB_NEXT}};
    for (size_t i = 0; i < sizeof TWICE / sizeof *TWICE; i++) {
        d.key[TWICE[i].key] = 1, d.pad[1] = (UiPad){TWICE[i].button, 0, 0, 1, PAD_FAMILY_KEYBOARD};
        CHECK(acts_of(&in, &m, &d, 7 + 2 * i, a) == 1 && a[0].kind == TWICE[i].act);
        d.key[TWICE[i].key] = 0, d.pad[1].buttons = 0;
        CHECK_EQ(acts_of(&in, &m, &d, 8 + 2 * i, a), 0);
    }
    m.dialog = UI_DLG_KEY;
    d.key[PLAT_KEY_K] = 1, d.pad[1].buttons = PAD_B;
    CHECK(acts_of(&in, &m, &d, 20, a) == 1 && a[0].kind == UI_ACT_KEY && a[0].arg == PLAT_KEY_K);
    d.key[PLAT_KEY_K] = 0, d.pad[1] = (UiPad){0};
    acts_of(&in, &m, &d, 21, a);
    m.dialog = UI_DLG_NONE;
    // a held direction: once, then after 380 ms every 90 ms
    d.key[PLAT_KEY_DOWN] = 1;
    CHECK(acts_of(&in, &m, &d, 1000000000ull, a) == 1 && a[0].kind == UI_ACT_DOWN);
    CHECK_EQ(acts_of(&in, &m, &d, 1300000000ull, a), 0);
    CHECK_EQ(acts_of(&in, &m, &d, 1380000000ull, a), 1);
    CHECK_EQ(acts_of(&in, &m, &d, 1400000000ull, a), 0);
    CHECK_EQ(acts_of(&in, &m, &d, 1470000000ull, a), 1);
    d.key[PLAT_KEY_DOWN] = 0;
    acts_of(&in, &m, &d, 1500000000ull, a);
    // a controller: A, B, X, Y, L, R; Plus and Minus together close; the prompts follow it
    d.pad[3] = (UiPad){PAD_A, 0, 0, 1, "xbox"};
    CHECK(acts_of(&in, &m, &d, 2000000000ull, a) == 1 && a[0].kind == UI_ACT_ACCEPT);
    CHECK(in.used == UI_USED_PAD && !strcmp(in.pad_family, "xbox"));
    d.pad[3].buttons = PAD_Y;
    CHECK(acts_of(&in, &m, &d, 2100000000ull, a) == 1 && a[0].kind == UI_ACT_RESTORE_TAB);
    d.pad[3].buttons = PAD_R;
    CHECK(acts_of(&in, &m, &d, 2200000000ull, a) == 1 && a[0].kind == UI_ACT_TAB_NEXT);
    d.pad[3].buttons = PAD_PLUS;
    d.pad[0] = (UiPad){PAD_MINUS, 0, 0, 1, "xbox"};
    CHECK_EQ(acts_of(&in, &m, &d, 2250000000ull, a), 0);
    d.pad[3].buttons = PAD_PLUS | PAD_MINUS;
    CHECK(acts_of(&in, &m, &d, 2300000000ull, a) == 1 && a[0].kind == UI_ACT_CLOSE);
    d.pad[0] = (UiPad){0};
    d.pad[3].buttons = 0, d.pad[3].ly = PAD_STICK_MAX;            // the stick past half: up
    CHECK(acts_of(&in, &m, &d, 2400000000ull, a) == 1 && a[0].kind == UI_ACT_UP);
    d.pad[3].ly = 0;
    acts_of(&in, &m, &d, 2500000000ull, a);
    // the key dialog takes the next key as the button's; Esc cancels
    m.dialog = UI_DLG_KEY;
    d.key[PLAT_KEY_G] = 1;
    CHECK(acts_of(&in, &m, &d, 2600000000ull, a) == 1 && a[0].kind == UI_ACT_KEY && a[0].arg == PLAT_KEY_G);
    d.key[PLAT_KEY_G] = 0;
    m.dialog = UI_DLG_NONE;
    // the button dialog: any button of a pad is the answer, A and B too; no direction moves, Esc cancels
    d.pad[3] = (UiPad){0, 0, 0, 1, "xbox"};
    acts_of(&in, &m, &d, 2610000000ull, a);
    m.dialog = UI_DLG_BUTTON;
    d.pad[3].buttons = PAD_B;
    CHECK(acts_of(&in, &m, &d, 2620000000ull, a) == 1 && a[0].kind == UI_ACT_BUTTON && a[0].arg == 1);
    d.pad[3].buttons = PAD_DOWN;
    CHECK(acts_of(&in, &m, &d, 2630000000ull, a) == 1 && a[0].kind == UI_ACT_BUTTON && a[0].arg == 15);
    d.pad[3].buttons = 0, d.key[PLAT_KEY_G] = 1;
    CHECK_EQ(acts_of(&in, &m, &d, 2640000000ull, a), 0);
    d.key[PLAT_KEY_G] = 0, d.key[PLAT_KEY_ESCAPE] = 1;
    CHECK(acts_of(&in, &m, &d, 2650000000ull, a) == 1 && a[0].kind == UI_ACT_BACK);
    d.key[PLAT_KEY_ESCAPE] = 0;
    m.dialog = UI_DLG_NONE;
    // the open list of a row's values: the pointer moves its line, a click takes it
    m.hits[0] = (UiHit){0, 0, 2000, 2000, UI_HIT_BACK, 0};
    m.hits[1] = (UiHit){100, 100, 400, 46, UI_HIT_OPTION, 3};
    m.nhits = 2, d.scale = 1, d.mouse = (PlatMouse){120, 110, 1, 0, 0};
    CHECK(acts_of(&in, &m, &d, 2660000000ull, a) == 1 && a[0].kind == UI_ACT_OPTION_POINT && a[0].arg == 3);
    CHECK_EQ(in.used, UI_USED_MOUSE);
    d.mouse.buttons = 1;
    CHECK(acts_of(&in, &m, &d, 2670000000ull, a) == 1 && a[0].kind == UI_ACT_OPTION && a[0].arg == 3);
    d.mouse = (PlatMouse){900, 900, 1, 0, 0};
    acts_of(&in, &m, &d, 2680000000ull, a);
    d.mouse.buttons = 1;
    CHECK(acts_of(&in, &m, &d, 2690000000ull, a) == 1 && a[0].kind == UI_ACT_BACK);   // outside: closes it
    d.mouse.buttons = 0;
    acts_of(&in, &m, &d, 2695000000ull, a);
    // the mouse: virtual units from pixels through the list's mapping; a click on a value's right arrow steps it
    m.hits[0] = (UiHit){100, 100, 400, 46, UI_HIT_ITEM, 5};
    m.hits[1] = (UiHit){460, 100, 30, 46, UI_HIT_RIGHT, 5};
    m.nhits = 2;
    d.scale = 0.5f, d.ox = 10, d.oy = 0;
    d.mouse = (PlatMouse){10 + 470 / 2, 120 / 2, 1, 1, 0};
    CHECK(acts_of(&in, &m, &d, 2700000000ull, a) >= 1);
    CHECK(a[0].kind == UI_ACT_CLICK && a[0].arg == 5 && a[0].arg2 == 1);
    d.mouse.buttons = 0, d.mouse.wheel = -1;
    CHECK(acts_of(&in, &m, &d, 2800000000ull, a) == 1 && a[0].kind == UI_ACT_SCROLL && a[0].arg == -1);
}

// ---- the gamepad's buttons page: a button chosen by pressing it, swapped with the one that had it, live and saved in
// gamepad-map; Default puts one back; a cancel changes nothing
static void t_pad_buttons(Cpu *c) {
    (void)c;
    CfgStore *s = fresh_store();
    for (int k = 0; k < CFG_CAP_COUNT; k++) cfg_store_capability(s, (CfgCapability)k, has_all, NULL);
    UiMenu m = {0};
    ui_menu_init(&m, s);
    int page = -1;
    for (int p = 0; p < CFG_TABLE.npages; p++)
        if (!strcmp(CFG_TABLE.pages[p].id, "pad-buttons")) page = p;
    CHECK(page >= 0);
    m.level[m.depth++] = (UiLevel){page, -1, 0};
    ui_menu_refresh(&m, 1);
    CHECK_EQ(ui_menu_page_kind(&m), UI_PAGE_BUTTONS);
    CHECK_EQ(m.nitems, 16);
    int row = cfg_menu_row(s, "gamepad-map");
    CfgRowState st;
    char name[96];
    CHECK(ui_menu_button_name(&m, 0, name, sizeof name) && !strcmp(name, ui_str("ui.target.A")));
    ui_menu_act(&m, (UiAct){UI_ACT_ACCEPT, 0, 0}, 1);   // the first item: A
    CHECK(m.dialog == UI_DLG_BUTTON && m.capture == 0);
    ui_menu_act(&m, (UiAct){UI_ACT_BACK, 0, 0}, 1);
    cfg_menu_row_state(s, row, &st);
    CHECK(!m.dialog && !strcmp(st.value, "default"));
    ui_menu_act(&m, (UiAct){UI_ACT_ACCEPT, 0, 0}, 1);
    ui_menu_act(&m, (UiAct){UI_ACT_BUTTON, 8, 0}, 1);   // ZL
    cfg_menu_row_state(s, row, &st);
    CHECK(!m.dialog && !strcmp(st.value, "A=ZL,ZL=A") && !st.pending_restart);
    CHECK(!ui_menu_button_name(&m, 8, name, sizeof name) && !strcmp(name, ui_str("ui.target.A")));
    ui_menu_act(&m, (UiAct){UI_ACT_DEFAULT, 0, 0}, 1);
    cfg_menu_row_state(s, row, &st);
    CHECK(!strcmp(st.value, "default"));
    ui_menu_free(&m);
    cfg_store_free(s);
}

// ---- the mailbox: the producer never waits; the consumer takes the newest copy once
static void t_mailbox(Cpu *c) {
    (void)c;
    OvMailbox mb = {0};
    OvVertex v[3] = {{0, 0, 0, 0, 1}, {1, 0, 0, 0, 2}, {0, 1, 0, 0, 3}};
    uint32_t idx[3] = {0, 1, 2};
    OvCmd cmd = {0, 3, {0, 0, 8, 8}, OV_TEX_ATLAS};
    OvList l = {8, 8, v, idx, &cmd, 3, 3, 1, {NULL, NULL}};
    CHECK(ov_mailbox_take(&mb) == NULL);
    ov_mailbox_put(&mb, &l);
    v[0].rgba = 99;                                            // the caller's list may change at once
    l.nv = 2;
    ov_mailbox_put(&mb, &l);                                   // a newer one before the consumer looked
    OvCopy *got = ov_mailbox_take(&mb);
    CHECK(got != NULL && !got->hidden);
    CHECK(got && got->list.nv == 2 && got->list.v[0].rgba == 99);
    CHECK(ov_mailbox_take(&mb) == NULL);                       // nothing new
    ov_mailbox_put(&mb, NULL);
    got = ov_mailbox_take(&mb);
    CHECK(got && got->hidden);
    for (int i = 0; i < 3; i++) ov_mailbox_put(&mb, &l), ov_mailbox_take(&mb);   // each of the three copies grown
    uint64_t allocs = mb.allocs;
    for (int i = 0; i < 100; i++) ov_mailbox_put(&mb, &l), ov_mailbox_take(&mb);
    CHECK_EQ(mb.allocs, allocs);                               // a steady list allocates nothing
    ov_mailbox_free(&mb);
    OvStats st;
    gfx_null_overlay.stats(&st);
    uint32_t w = 1, h = 1;
    CHECK_EQ(gfx_null_overlay.target(&w, &h), 0);
    CHECK_EQ(st.drawn, 0);
}

// window-size (plano-23 stage 2), from ui-appliers: the size reaches the present thread's request; a bad size is
// refused with the check's reason; a size dragged by hand is saved and listed by the row; in full screen the row is
// hidden and a size chosen meanwhile is kept for leaving it. Leaves full screen on and 1280x720 chosen.
static void appliers_window_size(CfgStore *s) {
    char why[256], size[24];
    int mode, full, remake, pending, ws = cfg_menu_row(s, "window-size");
    CfgRowState st;
#define SET(row, v) CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, row), v, why, sizeof why), CFG_SET_DONE)
    SET("window-size", "1920x1080");
    vk_present_window_wanted(size, sizeof size, &pending);
    CHECK(!strcmp(size, "1920x1080") && pending == 1);
    CHECK_EQ(cfg_menu_set(s, ws, "320x200", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK(strstr(why, "640x360") != NULL);
    CHECK_EQ(cfg_menu_set(s, ws, "big", why, sizeof why), CFG_SET_BAD_VALUE);
    CHECK_EQ(vk_present_window_dragged(1700, 956), 1);
    vk_present_window_wanted(size, sizeof size, &pending);
    CHECK(!strcmp(size, "1700x956") && pending == 0);   // the window already has it: not resized again
    CHECK(!strcmp(cfg_str("window-size"), "1700x956"));
    CfgChoiceItem items[16];
    int nitems = cfg_menu_choices(s, ws, items, 16);
    CHECK(nitems == 7 && !strcmp(items[6].value, "1700x956") && !strcmp(items[6].name, "1700 \xc3\x97 956"));
    CHECK_EQ(vk_present_window_dragged(320, 200), 0);   // smaller than the setting takes: not saved
    CHECK(!strcmp(cfg_str("window-size"), "1700x956"));
    SET("window-size", "2560x1440");
    CHECK_EQ(cfg_menu_choices(s, ws, items, 16), 6);    // a listed size: no extra item
    cfg_menu_row_state(s, ws, &st);
    CHECK(st.shown == CFG_SHOWN || st.shown == CFG_HIDDEN_CAPABILITY);   // the capability is the desktop's
    SET("fullscreen", "1");
    vk_present_wanted(&mode, &full, &remake);
    CHECK(full == 1 && mode == VK_PM_MAILBOX);
    cfg_menu_row_state(s, ws, &st);
    CHECK_EQ(st.shown, CFG_HIDDEN_SETTING);   // hidden in full screen
    SET("window-size", "1280x720");           // from the launcher or the file meanwhile: for leaving full screen
    vk_present_window_wanted(size, sizeof size, &pending);
    CHECK(!strcmp(size, "1280x720") && pending == 1);
#undef SET
}

// Register the graphics settings before loading the file, in the same order as main. A pending change
// must survive the next start without resizing a shadow map in the current game.
// doc: docs/dev/reference/vk-backend.md#optional-scene-quality
static void shadow_restart(void) {
    char dir[1100], path[1200], why[192];
    int ok = st_folder("ui-shadow", dir, sizeof dir);
    CHECK(ok);
    if (!ok) return;
    plat_mkdir_p(dir);
    snprintf(path, sizeof path, "%s/settings.toml", dir);
    for (int run = 0; run < 3; run++) {
        CfgStore *s = fresh_store(), *was = cfg_main_swap(s);
        vk_live_settings();
        CHECK(cfg_store_load(s, path));
        CHECK_EQ(vk_shadow_hd(), run == 1);
        if (run < 2) {
            int row = cfg_menu_row(s, "shadow-hd");
            CHECK_EQ(cfg_menu_set(s, row, run ? "0" : "1", why, sizeof why), CFG_SET_DONE);
            CHECK_EQ(vk_shadow_hd(), run == 1);
            CfgRowState st;
            cfg_menu_row_state(s, row, &st);
            CHECK(st.pending_restart);
        }
        cfg_main_swap(was);
        cfg_store_free(s);
    }
}

static int visible_row(CfgStore *s, const char *id) {
    CfgRowState row;
    cfg_menu_row_state(s, cfg_menu_row(s, id), &row);
    return row.shown == CFG_SHOWN;
}

// A PC without vendor libraries must still be able to bypass both filters and recover its own choice.
// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
static void aa_restart(void) {
    char dir[1100], path[1200], why[192];
    int ok = st_folder("ui-aa-restart", dir, sizeof dir);
    CHECK(ok);
    if (!ok) return;
    plat_mkdir_p(dir);
    snprintf(path, sizeof path, "%s/settings.toml", dir);
    for (int run = 0; run < 5; run++) {
        CfgStore *s = fresh_store(), *was = cfg_main_swap(s);
        vk_live_settings();
        CHECK(cfg_store_load(s, path));
        int row = cfg_menu_row(s, "upscaler"), off = run & 1;
        CfgChoiceItem choices[6];
        CHECK_EQ(cfg_menu_choices(s, row, choices, 6), 2);
        CHECK(!strcmp(choices[0].value, "game") && !strcmp(choices[1].value, "off"));
        CHECK_EQ(vk_aa_disabled(), off);
        CHECK_EQ(vk_fxaa_enabled(), run == 0 || run == 2);
        CHECK_EQ(vk_smaa_level(), run == 4 ? 3 : 0);
        CHECK_EQ(vk_scene_smaa(), run == 4);
        CHECK(!strcmp(cfg_str("smaa"), run < 3 ? "off" : "high"));
        CHECK(!strcmp(cfg_str("fxaa"), run < 3 ? "1" : "0"));
        CHECK_EQ(visible_row(s, "fxaa"), !off);
        CHECK_EQ(visible_row(s, "smaa"), !off);
        CHECK_EQ(visible_row(s, "smaa-scene"), run == 4);
        CHECK(visible_row(s, "scene-scale") && !visible_row(s, "upscale-quality"));
        if (run == 2) {
            CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "smaa"), "high", why, sizeof why), CFG_SET_DONE);
            CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "smaa-scene"), "1", why, sizeof why), CFG_SET_DONE);
        }
        if (run < 4) {
            CHECK_EQ(cfg_menu_set(s, row, off ? "game" : "off", why, sizeof why), CFG_SET_DONE);
            CHECK_EQ(vk_aa_disabled(), off);   // the run keeps its method, the menu previews the change
            CHECK_EQ(visible_row(s, "fxaa"), off);
            CHECK_EQ(visible_row(s, "smaa"), off);
            CHECK_EQ(visible_row(s, "smaa-scene"), run == 3);
        } else {
            CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "smaa-scene"), "0", why, sizeof why), CFG_SET_DONE);
            CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, "fxaa"), "1", why, sizeof why), CFG_SET_DONE);
        }
        cfg_main_swap(was);
        cfg_store_free(s);
    }
}

// ---- the appliers: each live row of the menu reaches its module at once
static void t_appliers(Cpu *c) {
    (void)c;
    shadow_restart();
    aa_restart();
    CfgStore *s = fresh_store(), *was = cfg_main_swap(s);
    nvn_pace_settings();
    vk_present_settings();
    vk_live_settings();
    ui_settings();
    char why[256];
    int mode, full, remake;
#define SET(row, v) CHECK_EQ(cfg_menu_set(s, cfg_menu_row(s, row), v, why, sizeof why), CFG_SET_DONE)
    CHECK(vk_fxaa_enabled());
    // the monitor's AA is the pass of the last picture, not the setting: a menu without a scene has none
    vk_fxaa_present();
    CHECK(!vk_fxaa_drawn());
    vk_fxaa_note();
    CHECK(!vk_fxaa_drawn());
    vk_fxaa_present();
    CHECK(vk_fxaa_drawn());
    vk_fxaa_present();
    CHECK(!vk_fxaa_drawn());
    CHECK_EQ(vk_smaa_level(), 0);
    CHECK(!vk_texture_af() && !vk_scene_gtao() && !vk_scene_smaa() && !vk_shadow_hd());
    SET("texture-af", "1");
    SET("gtao", "1");
    SET("smaa-scene", "1");
    CHECK(vk_texture_af() && vk_scene_gtao() && !vk_scene_smaa());
    SET("smaa", "low");
    CHECK(vk_scene_smaa());
    SET("texture-af", "0");
    SET("gtao", "0");
    SET("smaa-scene", "0");
    CHECK(!vk_texture_af() && !vk_scene_gtao() && !vk_scene_smaa());
    CHECK_EQ(vk_smaa_level(), 1);
    SET("smaa", "medium");
    CHECK_EQ(vk_smaa_level(), 2);
    SET("smaa", "high");
    CHECK_EQ(vk_smaa_level(), 3);
    CHECK(!vk_fxaa_enabled());
    CHECK(!strcmp(cfg_str("fxaa"), "0"));
    SET("fxaa", "1");
    CHECK(vk_fxaa_enabled());
    CHECK_EQ(vk_smaa_level(), 0);
    CHECK(!strcmp(cfg_str("smaa"), "off"));
    SET("smaa", "medium");
    CHECK(!vk_fxaa_enabled());
    SET("smaa", "off");
    CHECK_EQ(vk_smaa_level(), 0);
    CHECK(!vk_fxaa_enabled());
    SET("fxaa", "1");
    CHECK(vk_fxaa_enabled());
    SET("vrr", "on");
    SET("vrr", "off");
    SET("vrr", "auto");
    SET("present-mode", "auto");
    vk_present_wanted(&mode, &full, &remake);
    CHECK_EQ(mode, VK_PM_AUTO);
    SET("present-mode", "immediate");
    vk_present_wanted(&mode, &full, &remake);
    CHECK(mode == VK_PM_IMMEDIATE && remake == 1);             // the swapchain is made again with the other mode
    SET("present-mode", "mailbox");
    SET("slot-phase", "follow");   // the window's next present places its slot by follow's rule
    CHECK_EQ(nvn_pace_mode(), NVN_SLOT_FOLLOW);
    SET("slot-phase", "fixed");
    CHECK_EQ(nvn_pace_mode(), NVN_SLOT_FIXED);
    SET("slot-phase", "follow");
    appliers_window_size(s);
    SET("vk-mem-trim", "0");
    CHECK_EQ(vk_mem_trim_set(-1), 0);
    SET("vk-indirect-draws", "0");
    CHECK_EQ(vk_indirect_set(-1), 0);
    SET("vk-viewport-fix", "0");
    CHECK_EQ(vk_viewport_fix_set(-1), 0);
    // vk-translate and vk-validation have no row since plano-23 stage 1 (command-line options, read at the start)
    CHECK(cfg_menu_row(s, "vk-translate") < 0 && cfg_menu_row(s, "vk-validation") < 0);
    int translate = g_vkcfg.translate;
    SET("vk-serial", "1");
    CHECK_EQ(g_vkcfg.serial, 1);
    SET("menu-size", "large");
    CHECK_EQ(ui_size_percent(), 133);
    SET("perf-monitor", "breakdown");   // the monitor's level, and its frame ring recording
    CHECK(ui_perf_mode() == UI_PERF_BREAKDOWN && perf_frames_on() == 1);
    SET("perf-position", "bottom-left");
    CHECK_EQ(ui_perf_corner(), UI_PERF_BOTTOM_LEFT);
    // back to the defaults, which the modules then hold again
    CHECK(cfg_menu_restore(s, CFG_RESTORE_ALL, 0) > 0);
    vk_present_wanted(&mode, &full, &remake);
    CHECK(mode == VK_PM_FIFO && full == 0);
    char size[24];
    int pending;
    vk_present_window_wanted(size, sizeof size, &pending);
    CHECK(!strcmp(size, "auto") && !strcmp(cfg_str("window-size"), "auto"));
    CHECK(!strcmp(nvn_pace_mode_name(nvn_pace_mode()), cfg_str("slot-phase")));   // the table's default
    CHECK(vk_mem_trim_set(-1) == 1 && vk_indirect_set(-1) == 1 && vk_viewport_fix_set(-1) == 1);
    CHECK(g_vkcfg.translate == translate && g_vkcfg.serial == 0 && ui_size_percent() == 100);
    CHECK(ui_perf_mode() == UI_PERF_OFF && ui_perf_corner() == UI_PERF_TOP_RIGHT && perf_frames_on() == 0);
#undef SET
    cfg_main_swap(was);   // the test's store is kept: a module may still hold one of its strings
}

// ---- a line break in a wrapped text starts a line, after a word as after a space; two leave an empty line (the
// Upscaler's status lines; before 2026-12-11 a break right after a word was drawn inside the line)
static void t_text_breaks(Cpu *c) {
    (void)c;
    char why[256];
    st_golden_fonts();
    int fonts = ui_fonts_open(why, sizeof why);
    CHECK(fonts);
    if (!fonts) return;
    UiList l = {0};
    ui_list_begin(&l, 1920, 1080, 1.0f);
    UiStyle p = {16, UI_REGULAR, 0, 0, 0xffffffffu};
    CHECK_EQ(ui_text_wrap(&l, 0, 0, 1000, 20, 0, "one two", &p, 0), 1);
    CHECK_EQ(ui_text_wrap(&l, 0, 0, 1000, 20, 0, "one\ntwo", &p, 0), 2);
    CHECK_EQ(ui_text_wrap(&l, 0, 0, 1000, 20, 0, "one \ntwo", &p, 0), 2);
    CHECK_EQ(ui_text_wrap(&l, 0, 0, 1000, 20, 0, "one\n\ntwo\nthree", &p, 0), 4);
    CHECK_EQ(ui_text_wrap(&l, 0, 0, 1000, 20, 0, "\none", &p, 0), 2);
    // a path wider than the line goes on after a slash; a word without one keeps its line whole
    static const char LONG[] = "in C:/aaaaaaaaaaaaaaaaaaaa/bbbbbbbbbbbbbbbbbbbb/cc";
    UiTextLine at[4];
    CHECK_EQ(ui_text_lines(&l, 300, LONG, &p, at, 4), 3);
    CHECK(LONG[at[1].start] == 'C' && LONG[at[2].start - 1] == '/');
    CHECK_EQ(ui_text_wrap(&l, 0, 0, 60, 20, 0, "aaaaaaaaaaaaaaaaaaaaaaaaaaaa", &p, 0), 1);
    ui_list_free(&l);
}

// ---- the upscaling rows (ui.md#the-upscaling-rows) over a fake back end: the Upscaler's help pane with one status
// line per engine in each state, in both languages; Native named per engine; each Quality's size from the engine's own
// answer, else from the documented shares; the size of the game's picture before its first frame
// The help pane's text has line (an exact one, after a line break).
static int help_line(UiMenu *m, const char *line) {
    char text[2048], want[700];
    ui_menu_value_help(m, cfg_menu_row(m->store, "upscaler"), text, sizeof text);
    snprintf(want, sizeof want, "\n%s", line);
    const char *at = strstr(text, want);
    if (at && (at[strlen(want)] == '\n' || !at[strlen(want)])) return 1;
    rt_say("selftest: ui-upscale: \"%s\" not in \"%s\"", line, text);
    return 0;
}

static const char *quality_text(UiMenu *m, const char *quality) {
    static char out[160];
    char why[128];
    int q = cfg_menu_row(m->store, "upscale-quality");
    cfg_menu_set(m->store, q, quality, why, sizeof why);
    ui_menu_value_text(m, q, out, sizeof out);
    return out;
}

// Also cover compatible FSR on NVIDIA and Intel. A hidden option must stay out of the help pane.
static void vendor_choices(void) {
    static const char *const names[] = {"dlss", "fsr", "xess"};
    static const char *const labels[] = {"DLSS", "FSR", "XeSS"};
    static const CfgCapability caps[] = {CFG_CAP_DLSS, CFG_CAP_FSR, CFG_CAP_XESS};
    for (int vendor = 0; vendor < 3; vendor++) {
        CfgStore *s = fresh_store();
        int up = cfg_menu_row(s, "upscaler");
        cfg_store_capability(s, caps[vendor], has_all, NULL);
        cfg_store_capability(s, CFG_CAP_FSR, has_all, NULL);
        cfg_store_capability(s, CFG_CAP_UPSCALE_AUTO, has_all, NULL);
        for (int k = 0; k < 3; k++)
            g_up[k] = (GfxUpscaleStatus){.state = GFX_UPSCALE_READY, .preferred = k == vendor};
        UiMenu m = {0};
        ui_menu_init(&m, s);
        char text[2048], why[128];
        ui_menu_value_help(&m, up, text, sizeof text);
        CHECK(cfg_menu_offered(s, up, "auto"));
        for (int k = 0; k < 3; k++) {
            int offered = k == vendor || k == GFX_UPSCALER_FSR;
            CHECK_EQ(cfg_menu_offered(s, up, names[k]), offered);
            CHECK_EQ(strstr(text, labels[k]) != NULL, offered);
            if (!offered) {
                CHECK_EQ(cfg_menu_set(s, up, names[k], why, sizeof why), CFG_SET_BAD_VALUE);
                continue;
            }
            CHECK_EQ(cfg_menu_set(s, up, names[k], why, sizeof why), CFG_SET_DONE);
            CHECK(visible_row(s, "upscale-quality") && !visible_row(s, "scene-scale"));
            CHECK(!visible_row(s, "fxaa") && !visible_row(s, "smaa") && !visible_row(s, "smaa-scene"));
            CHECK_EQ(visible_row(s, "dlss-model"), k == GFX_UPSCALER_DLSS);
            CHECK_EQ(visible_row(s, "upscale-sharpness"), k == GFX_UPSCALER_FSR);
            CHECK(!visible_row(s, "dlss5"));   // no model on this PC: no row
        }
        CHECK_EQ(cfg_menu_set(s, up, "auto", why, sizeof why), CFG_SET_DONE);
        ui_menu_value_text(&m, up, text, sizeof text);
        CHECK(strstr(text, labels[vendor]));
        CHECK(!visible_row(s, "dlss-model") && !visible_row(s, "upscale-sharpness"));
        ui_menu_free(&m);
        cfg_store_free(s);
    }
    memset(g_up, 0, sizeof g_up);
}

static void t_upscale(Cpu *c) {
    (void)c;
    char was[16], text[2048], why[128];
    snprintf(was, sizeof was, "%s", ui_strings_code());
    const GfxPerf *perf = gfx_perf();
    gfx_perf_set(&gfx_null_perf);   // no picture yet: the output's size comes from output-lines
    gfx_upscale_set(&FAKE_UP);
    ui_strings_language("en");
    vendor_choices();
    char *game[] = {"mtf-recomp", "--output-lines", "1080"};
    CfgStore *s = store_args(3, game);
    UiMenu m = {0};
    ui_menu_init(&m, s);
    int up = cfg_menu_row(s, "upscaler");
    // the probes still running: both checking; the chosen value's own help first
    g_up[0] = g_up[1] = (GfxUpscaleStatus){.state = GFX_UPSCALE_CHECKING};
    ui_menu_value_help(&m, up, text, sizeof text);
    const char *own = ui_str("setting.upscaler.choice.game.help");
    CHECK(!strncmp(text, own, strlen(own)));
    CHECK(help_line(&m, "DLSS: checking whether it can run here…"));
    CHECK(help_line(&m, "FSR: checking whether it can run here…"));
    // both can run, neither chosen
    g_up[0] = (GfxUpscaleStatus){.state = GFX_UPSCALE_READY, .model = 'k'};
    g_up[1] = (GfxUpscaleStatus){.state = GFX_UPSCALE_READY, .version = "FSR 4.0.2"};
    CHECK(help_line(&m, "DLSS: can run here (model K).") && help_line(&m, "FSR: can run here (FSR 4.0.2)."));
    g_up[0].model = 0;
    CHECK(help_line(&m, "DLSS: can run here (the driver's choice of model)."));
    // refusals in the player's words; the files' folder named
    g_up[0] = (GfxUpscaleStatus){.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_GPU};
    g_up[1] = (GfxUpscaleStatus){.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_NOT_INSTALLED};
    CHECK(help_line(&m, "DLSS: cannot run here: this graphics card does not support it."));
    CHECK(help_line(&m, "FSR: files missing. Install via Setup (AMD licence)."));
    g_up[0].why = GFX_UPSCALE_WHY_DRIVER, g_up[1].why = GFX_UPSCALE_WHY_SYSTEM;
    CHECK(help_line(&m, "DLSS: cannot run here: the graphics driver is too old or lacks a part it needs: update the "
                        "driver."));
    CHECK(help_line(&m, "FSR: cannot run here: its maker publishes no version for this system."));
    g_up[0].why = GFX_UPSCALE_WHY_FILES, g_up[1].why = GFX_UPSCALE_WHY_OTHER;
    CHECK(help_line(&m, "DLSS: cannot run here: its files could not be loaded (a damaged file, or a wrong path given "
                        "for them)."));
    CHECK(help_line(&m, "FSR: cannot run here: it refused to start (the log says why)."));
    g_up[0] = g_up[1] = (GfxUpscaleStatus){.state = GFX_UPSCALE_UNCHECKED};
    CHECK(help_line(&m, "DLSS: not checked in this run (the game is not drawing with Vulkan)."));
    // DLSS shown (after a restart): Native is DLAA; DLSS's shares until it answers, as NGX measured them; then its own
    int q = cfg_menu_row(s, "upscale-quality");
    CHECK_EQ(cfg_menu_set(s, up, "dlss", why, sizeof why), CFG_SET_DONE);
    ui_menu_value_help(&m, q, text, sizeof text);
    CHECK(!strcmp(text, ui_str("ui.upscale.native.dlss")));
    CHECK(!strcmp(quality_text(&m, "native"), "DLAA · 1920 × 1080"));
    CHECK(!strcmp(quality_text(&m, "balanced"), "Balanced · 1114 × 626"));
    CHECK(!strcmp(quality_text(&m, "performance"), "Performance · 960 × 540"));
    g_up_answers = 1;
    g_up[0] = g_up[1] = (GfxUpscaleStatus){.state = GFX_UPSCALE_READY};
    CHECK(!strcmp(quality_text(&m, "quality"), "Quality · 1903 × 1071"));
    CHECK(help_line(&m, "DLSS: can run here (the driver's choice of model)."));   // shown, not this run's: not chosen
    g_up_answers = 0;
    CHECK_EQ(cfg_menu_set(s, up, "xess", why, sizeof why), CFG_SET_DONE);
    CHECK(!strcmp(quality_text(&m, "native"), "Native AA · 1920 × 1080"));
    ui_menu_value_help(&m, q, text, sizeof text);
    CHECK(!strcmp(text, ui_str("ui.upscale.native.xess")));
    CHECK(!strcmp(quality_text(&m, "quality"), "Quality · 1129 × 635"));
    CHECK(!strcmp(quality_text(&m, "balanced"), "Balanced · 960 × 540"));
    CHECK(!strcmp(quality_text(&m, "performance"), "Performance · 835 × 470"));
    g_up[2] = (GfxUpscaleStatus){.state = GFX_UPSCALE_READY, .preferred = 1, .drawing = 1, .render_w = 960,
                                 .render_h = 540, .output_w = 1920, .output_h = 1080};
    CHECK(ui_upscale_frame(text, sizeof text) && !strcmp(text, "XeSS · 960 × 540 → 1920 × 1080"));
    g_up[2].render_w = 1920, g_up[2].render_h = 1080;
    CHECK(ui_upscale_frame(text, sizeof text) && !strcmp(text, "XeSS Native AA · 1920 × 1080"));
    g_up[2].neural = 1;
    CHECK(ui_upscale_frame(text, sizeof text) && !strcmp(text, "XeSS Native AA + DLSS 5 · 1920 × 1080"));
    g_up[2].neural = 0;
    // a menu has no 3D scene for the engine: the monitor names it all the same
    char run[2][24];
    snprintf(run[0], sizeof run[0], "%s", cfg_str("upscaler")), snprintf(run[1], sizeof run[1], "%s", cfg_str("upscale-quality"));
    cfg_set("upscaler", "xess", "upscale test"), cfg_set("upscale-quality", "native", "upscale test");
    CHECK(!ui_upscale_waiting());   // it drew the last picture
    g_up[2].drawing = 0;
    CHECK(ui_upscale_waiting() && !strcmp(ui_upscale_waiting(), "XeSS Native AA"));
    cfg_set("upscale-quality", "quality", "upscale test");
    CHECK(ui_upscale_waiting() && !strcmp(ui_upscale_waiting(), "XeSS"));
    g_up[2].state = GFX_UPSCALE_REFUSED;
    CHECK(!ui_upscale_waiting());   // it cannot run: the game's own picture
    cfg_set("upscaler", "game", "upscale test");
    g_up[2].state = GFX_UPSCALE_READY;
    CHECK(!ui_upscale_waiting());
    cfg_set("upscaler", run[0], "upscale test"), cfg_set("upscale-quality", run[1], "upscale test");
    g_up[2].drawing = 1;
    CHECK_EQ(cfg_menu_set(s, up, "auto", why, sizeof why), CFG_SET_DONE);
    CHECK(!strcmp(quality_text(&m, "native"), "Native AA · 1920 × 1080"));
    ui_menu_value_text(&m, up, text, sizeof text);
    CHECK(strstr(text, "XeSS") != NULL);
    g_up[2] = (GfxUpscaleStatus){0};
    CHECK(!ui_upscale_frame(text, sizeof text));
    // FSR this run's engine: Native is Native AA; FSR's shares; waiting, drawing, refused with the fallback said
    char *fsr[] = {"mtf-recomp", "--upscaler", "fsr", "--output-lines", "1080"};
    CfgStore *f = store_args(5, fsr);
    UiMenu mf = {0};
    ui_menu_init(&mf, f);
    ui_menu_value_help(&mf, q, text, sizeof text);
    CHECK(!strcmp(text, ui_str("ui.upscale.native.fsr")));
    CHECK(!strcmp(quality_text(&mf, "native"), "Native AA · 1920 × 1080"));
    CHECK(!strcmp(quality_text(&mf, "balanced"), "Balanced · 1129 × 635"));
    CHECK(!strcmp(quality_text(&mf, "ultra-performance"), "Ultra performance · 640 × 360"));
    ui_menu_value_help(&mf, q, text, sizeof text);
    CHECK(strcmp(text, ui_str("ui.upscale.native.fsr")));   // Native's own words only on Native
    g_up[0] = g_up[1] = (GfxUpscaleStatus){.state = GFX_UPSCALE_READY};
    CHECK(help_line(&mf, "FSR: ready (FSR), waiting for a 3D scene."));
    g_up[1] = (GfxUpscaleStatus){.state = GFX_UPSCALE_READY, .drawing = 1, .version = "FSR 3.1.6"};
    CHECK(help_line(&mf, "FSR: drawing the 3D scene (FSR 3.1.6)."));
    g_up[1] = (GfxUpscaleStatus){.state = GFX_UPSCALE_REFUSED, .why = GFX_UPSCALE_WHY_GPU};
    CHECK(help_line(&mf, "FSR: cannot run here: this graphics card does not support it. This run shows the game's own "
                         "picture; your choice stays saved."));
    // pt-BR
    ui_strings_language("pt-BR");
    g_up[0] = (GfxUpscaleStatus){.state = GFX_UPSCALE_CHECKING};
    CHECK(help_line(&mf, "DLSS: verificando se funciona aqui…"));
    CHECK(help_line(&mf, "FSR: não funciona aqui: esta placa de vídeo não o suporta. Nesta execução a imagem é a do "
                         "próprio jogo; sua escolha continua salva."));
    // A PC advertising only NVIDIA never shows either other technology, even in the detail pane.
    char *local[] = {"mtf-recomp"};
    CfgStore *one = store_args(1, local);
    cfg_store_capability(one, CFG_CAP_FSR, NULL, NULL);
    cfg_store_capability(one, CFG_CAP_XESS, NULL, NULL);
    UiMenu dropdown = {0};
    ui_menu_init(&dropdown, one);
    ui_menu_value_help(&dropdown, up, text, sizeof text);
    CHECK(strstr(text, "DLSS") && !strstr(text, "FSR") && !strstr(text, "XeSS"));
    act(&dropdown, UI_ACT_TAB, 1);
    for (int k = 0; k < 8 && focused_row(&dropdown) != up; k++) act(&dropdown, UI_ACT_DOWN, 0);
    CHECK_EQ(focused_row(&dropdown), up);
    act(&dropdown, UI_ACT_RIGHT, 0);   // Off still has scene scale
    CHECK_EQ(focused_row(&dropdown), up);
    act(&dropdown, UI_ACT_RIGHT, 0);   // Automatic removes scene scale above the method
    CHECK_EQ(focused_row(&dropdown), up);
    act(&dropdown, UI_ACT_RIGHT, 0);
    CHECK_EQ(focused_row(&dropdown), up);
    CHECK_EQ(cfg_menu_set(one, cfg_menu_row(one, "output-lines"), "1080", why, sizeof why), CFG_SET_DONE);
    CHECK(!strcmp(quality_text(&dropdown, "native"), "DLAA · 1920 × 1080"));
    act(&dropdown, UI_ACT_DEFAULT, 0);
    CHECK_EQ(focused_row(&dropdown), up);
    ui_menu_free(&dropdown);
    cfg_store_free(one);
    // no output-lines number: the game's own 2560 x 1440
    uint32_t w, h;
    ui_upscale_output(&m, &w, &h);
    CHECK(w == 1920 && h == 1080);
    char *plain[] = {"mtf-recomp"};
    CfgStore *p = store_args(1, plain);
    UiMenu mp = {0};
    ui_menu_init(&mp, p);
    ui_upscale_output(&mp, &w, &h);
    CHECK(w == 2560 && h == 1440);
    CHECK(!ui_upscale_render_size("game", "quality", 2560, 1440, &w, &h) && !w && !h);
    CHECK(!ui_upscale_render_size("dlss", "performance", 2560, 1440, &w, &h) && w == 1280 && h == 720);
    ui_menu_free(&mp), ui_menu_free(&mf), ui_menu_free(&m);
    cfg_store_free(p), cfg_store_free(f), cfg_store_free(s);
    gfx_upscale_set(NULL);
    gfx_perf_set(perf);
    ui_strings_language(was);
}

// ---- ui-frame: the banner, the card, the help card and the hint bar in the windows Longshot's menu is checked in, at
// the three sizes, with the bar shown, hidden and half way: inside the window, none over another, the rows inside the
// card, the two cards' bottoms level; and the measures at the medium size in the windows the plan gives them for
static int apart(UiRect a, UiRect b) {
    return a.x + a.w <= b.x + 0.01f || b.x + b.w <= a.x + 0.01f || a.y + a.h <= b.y + 0.01f || b.y + b.h <= a.y + 0.01f;
}

static int inside(UiRect a, UiRect b) {
    return a.x >= b.x - 0.01f && a.y >= b.y - 0.01f && a.x + a.w <= b.x + b.w + 0.01f && a.y + a.h <= b.y + b.h + 0.01f;
}

static void t_frame(Cpu *c) {
    (void)c;
    static const uint32_t WIN[6][2] = {{1280, 720}, {1280, 800}, {1920, 1080}, {2560, 1080}, {2560, 1440}, {3440, 1440}};
    UiList l = {0};
    UiFrame f;
    for (int k = 0; k < 6 * 3 * 3; k++) {
        const uint32_t *w = WIN[k / 9];
        ui_list_begin(&l, w[0], w[1], FIT_ZOOM[k / 3 % 3]);
        CHECK_EQ(ui_frame_size(&l), (UiSize)(k / 3 % 3));
        ui_frame(&l, (float)(k % 3) * 0.5f, &f);
        CHECK(inside(f.banner, f.screen) && inside(f.card, f.screen) && inside(f.help, f.screen) && inside(f.rows, f.card));
        CHECK(apart(f.card, f.help) && apart(f.card, f.banner) && apart(f.help, f.banner) && apart(f.card, f.bar) &&
              apart(f.help, f.bar) && apart(f.banner, f.bar));
        CHECK(fabsf(f.card.y + f.card.h - f.help.y - f.help.h) < 0.01f && f.help.w >= 500 && f.rows.h > 5 * UI_ROW_MIN);
        CHECK(k % 3 ? inside(f.bar, f.screen) || k % 3 == 1 : f.bar.y >= f.screen.y + f.screen.h - 0.01f);
    }
    static const struct { uint32_t w, h; int banner, bar, card, help, edge; } AT[] = {
        {1280, 720, 51, 32, 512, 480, 16}, {1920, 1080, 76, 48, 768, 720, 24}, {2560, 1440, 101, 64, 1024, 960, 32},
        {3840, 2160, 151, 96, 1536, 1440, 48}, {3440, 1440, 101, 64, 1376, 960, 32}};
    for (unsigned k = 0; k < sizeof AT / sizeof *AT; k++) {
        ui_list_begin(&l, AT[k].w, AT[k].h, 1.0f);
        ui_frame(&l, 1, &f);
        const float px[] = {f.banner.h, f.bar.h, f.card.w, f.help.w, f.card.x - f.screen.x};
        const int want[] = {AT[k].banner, AT[k].bar, AT[k].card, AT[k].help, AT[k].edge};
        for (int i = 0; i < 5; i++) CHECK(fabsf(px[i] * l.scale - (float)want[i]) <= 1.01f);
    }
    ui_list_free(&l);
}

// ---- ui-look: what the drawing gives the mouse, with keys and with the pointer; what moves takes its time
static int hits_of(const UiMenu *m, UiHitKind k) {
    int n = 0;
    for (int i = 0; i < m->nhits; i++) n += m->hits[i].kind == k;
    return n;
}

static void t_look(Cpu *c) {
    (void)c;
    char why[256];
    st_golden_fonts();
    int fonts = ui_fonts_open(why, sizeof why);
    CHECK(fonts);
    if (!fonts) return;
    ui_strings_language("en"), ui_fonts_prefer(ui_strings_face());
    CfgStore *s = fresh_store();
    UiMenu m = {0};
    UiList l = {0};
    ui_menu_init(&m, s);
    ui_menu_refresh(&m, 1);
    UiViewOptions keys = {.family = "keyboard"}, mouse = {.family = "keyboard", .pointer = 1, .mx = -1, .my = -1};
    ui_list_begin(&l, 1920, 1080, 1.0f);
    ui_view_draw(&l, &m, &keys);
    CHECK_EQ(hits_of(&m, UI_HIT_TAB), m.ntabs);
    CHECK(hits_of(&m, UI_HIT_ITEM) > 2 && hits_of(&m, UI_HIT_LEFT) == hits_of(&m, UI_HIT_RIGHT));
    for (int i = 0; i < m.nhits; i++)   // nothing under the pointer outside the window's cards and banner
        CHECK(m.hits[i].y + m.hits[i].h <= 1080 - UI_BAR_HEIGHT && m.hits[i].h > 0);
    act(&m, UI_ACT_DOWN, 0);
    act(&m, UI_ACT_DOWN, 0);
    act(&m, UI_ACT_ACCEPT, 0);
    ui_list_begin(&l, 1920, 1080, 1.0f);
    ui_view_draw(&l, &m, &keys);         // the list open: only its lines and what closes it
    UiOption opt[UI_MAX_OPTIONS];
    int cur;
    CHECK(m.list_open && hits_of(&m, UI_HIT_OPTION) == ui_menu_options(&m, m.level[0].focus, opt, UI_MAX_OPTIONS, &cur));
    CHECK(hits_of(&m, UI_HIT_ITEM) == 0 && hits_of(&m, UI_HIT_TAB) == 0 && hits_of(&m, UI_HIT_BACK) == 1);
    act(&m, UI_ACT_BACK, 0);
    act(&m, UI_ACT_RESTORE_TAB, 0);
    ui_view_draw(&l, &m, &keys);
    CHECK(m.nhits == 2 && hits_of(&m, UI_HIT_ANSWER) == 2);
    act(&m, UI_ACT_BACK, 0);
    // the bar goes when the pointer is used, over UI_MOTION_NS; a clock of 0 has it there at once
    const uint64_t t = 1000000000ull;
    UiMotion a = {0};
    CHECK(ui_motion(&a, 1, t) == 1);
    CHECK(ui_motion(&a, 0, t) == 1);
    float half = ui_motion(&a, 0, t + UI_MOTION_NS / 2);
    CHECK(half > 0 && half < 0.5f);      // eased out: most of the way by half the time
    CHECK(ui_motion(&a, 1, t + UI_MOTION_NS / 2) == half);   // turned back on its way: from where it is
    CHECK(ui_motion(&a, 1, t + 2 * UI_MOTION_NS) == 1);
    CHECK(ui_motion(&a, 0, 0) == 0);
    ui_view_draw(&l, &m, &mouse);
    CHECK(m.bar.to == 0);
    // a see-through bar (the scroll bar's shape) drawn by the CPU rasteriser: no pixel gets it twice
    static uint8_t rgb[64 * 400 * 3];
    ui_list_begin(&l, 64, 400, 1.0f);
    float k = 1 / l.scale;   // a pixel, in units
    UiRect sc = ui_screen(&l);
    ui_round_rect(&l, (UiRect){sc.x + 20 * k, sc.y + 10 * k, 6 * k, 380 * k}, 3 * k, UI_RGBA(255, 255, 255, 128));
    ui_list_textures(&l, ui_atlas(), NULL);
    OvList bar = ui_list_view(&l);
    ui_raster(&bar, rgb, 64, 400, 64 * 3);
    int most = 0;
    for (size_t i = 0; i < sizeof rgb; i++) most = rgb[i] > most ? rgb[i] : most;
    CHECK_EQ(most, 128);
    // a title takes the focus only when it has something to close (the players' page has one that has not)
    for (int p = 0; p < CFG_TABLE.npages; p++)
        if (!strcmp(CFG_TABLE.pages[p].id, "players")) m.level[m.depth++] = (UiLevel){p, -1, 0};
    ui_menu_refresh(&m, 1);
    int empty = 0;
    for (int i = 0; i + 1 < m.nitems; i++) {
        int none = ui_menu_is_head(m.items[i]) && ui_menu_is_head(m.items[i + 1]);
        empty += none;
        if (ui_menu_is_head(m.items[i])) CHECK_EQ(ui_menu_focusable(&m, i), !none);
    }
    CHECK(empty > 0);
    ui_list_free(&l);
    ui_menu_free(&m);
    cfg_store_free(s);
}

const SelfTest st_ui[] = {
    {"ui-frame", NULL, t_frame},
    {"ui-look", NULL, t_look},
    {"ui-golden", NULL, t_golden},
    {"ui-menu", NULL, t_menu},
    {"ui-menu-fit", NULL, t_menu_fit},
    {"ui-glyphs", NULL, t_glyphs},
    {"ui-wrap", NULL, t_wrap},
    {"ui-upscale", NULL, t_upscale},
    {"ui-text-breaks", NULL, t_text_breaks},
    {"ui-menu-preset", NULL, t_menu_preset},
    {"ui-hd-page", NULL, t_hd_page},
    {"ui-applet-screen", NULL, t_applet_screen},
    {"ui-input", NULL, t_input},
    {"ui-pad-buttons", NULL, t_pad_buttons},
    {"ui-mailbox", NULL, t_mailbox},
    {"ui-appliers", NULL, t_appliers},
    {NULL, NULL, NULL},
};
