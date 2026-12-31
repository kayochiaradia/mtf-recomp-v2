// The menu drawn by the CPU (see ui_render.h). doc: docs/dev/reference/ui.md#the-cpu-rasteriser
#include "ui_render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/png.h"
#include "platform/platform.h"
#include "ui_applet.h"
#include "ui_font.h"
#include "ui_image.h"
#include "ui_menu.h"
#include "ui_pages.h"
#include "ui_perf.h"
#include "ui_perf_render.h"
#include "ui_raster.h"
#include "ui_strings.h"
#include "ui_text.h"
#include "ui_theme.h"
#include "ui_view.h"

// A plain backdrop where the game's picture would be: a dark blue to teal gradient with a lighter band (no game art).
static void backdrop(uint8_t *rgb, uint32_t w, uint32_t h) {
    for (uint32_t y = 0; y < h; y++) {
        float t = (float)y / (float)(h > 1 ? h - 1 : 1);
        for (uint32_t x = 0; x < w; x++) {
            float s = (float)x / (float)(w > 1 ? w - 1 : 1), band = s + t > 0.9f && s + t < 1.1f ? 18.0f : 0.0f;
            uint8_t *p = rgb + ((size_t)y * w + x) * 3;
            p[0] = (uint8_t)(20 + 30 * s + band), p[1] = (uint8_t)(40 + 70 * t + band), p[2] = (uint8_t)(70 + 60 * t);
        }
    }
}

static UiStyle style(float size, UiWeight w, uint32_t rgba) { return (UiStyle){size, w, 0, 0, rgba, UI_FONT_STANDARD}; }

// The menu's shapes: a card with its shadow, a row, a focused one with its outline, a list with two square corners.
static void golden_card(UiList *l) {
    UiRect card = {880, 410, 220, 150};
    ui_shadow(l, card, UI_R_CARD, 6, 24, UI_C_SHADOW);
    ui_round_rect(l, card, UI_R_CARD, UI_C_CARD);
    ui_round_rect(l, (UiRect){892, 424, 196, 40}, UI_R_ROW, UI_C_SUNKEN);
    ui_round_rect(l, (UiRect){892, 470, 196, 40}, UI_R_ROW, UI_C_HOVER);
    ui_round_border(l, (UiRect){892, 470, 196, 40}, UI_R_ROW, 2, UI_C_FOCUS);
    ui_round_rect4(l, (UiRect){892, 516, 196, 32}, (const float[4]){0, 0, UI_R_ROW, UI_R_ROW}, UI_C_RAISED);
}

// Every kind of thing the menu draws, at fixed places: shapes, gradients, the logo, clipped text in Latin, Cyrillic,
// Han and Hangul with each weight, button icons of two families and a key cap.
static void golden_scene(UiList *l) {
    ui_rect(l, (UiRect){0, 0, UI_VW, UI_VH}, UI_C_BACKDROP);
    ui_rect_hgrad(l, (UiRect){80, 80, 760, 120}, UI_C_DANGER, UI_C_ACCENT);
    ui_rect_vgrad(l, (UiRect){880, 80, 200, 300}, UI_C_GOOD, UI_RGBA(30, 60, 120, 255));
    ui_round_rect(l, (UiRect){1140, 80, 300, 120}, 18, UI_C_SAND);
    ui_circle(l, 1580, 140, 60, UI_C_WARN);
    ui_glow(l, (UiRect){1180, 260, 220, 90}, 30, UI_C_GOOD);
    ui_rect(l, (UiRect){1180, 260, 220, 90}, UI_C_CARD);
    const float tri[6] = {1520, 380, 1700, 260, 1760, 400};
    ui_convex(l, tri, 3, UI_C_WARN, 1.5f);
    ui_logo(l, (UiRect){80, 240, 128, 128});
    ui_logo(l, (UiRect){230, 270, 46, 46});
    golden_card(l);
    static const struct { UiWeight w; float size; const char *s; } LINES[] = {
        {UI_EXTRABOLD, 56, "Settings · Configurações"},
        {UI_BOLD, 40, "Vibração · Größe · Ñandú · Œuvre"},
        {UI_SEMIBOLD, 40, "Русский · Ελληνικά"},
        {UI_REGULAR, 40, "日本語 · 简体中文 · 繁體中文 · 한국어"},
    };
    float y = 470;
    for (unsigned i = 0; i < sizeof LINES / sizeof LINES[0]; i++, y += 84) {
        UiStyle st = style(LINES[i].size, LINES[i].w, UI_C_INK);
        ui_text(l, 80, y, LINES[i].s, &st);
    }
    UiStyle up = {22, UI_BOLD, 3, 1, UI_C_MUTED, UI_FONT_STANDARD};
    ui_text(l, 80, y, "upper case · letter spacing", &up);
    static const struct { UiWeight w; UiFont font; float size; const char *s; } MENU[] = {   // the menu's own faces
        {UI_REGULAR, UI_FONT_MENU, 32, "Suavização de bordas · 60 Hz · µ"},
        {UI_BOLD, UI_FONT_MENU, 32, "Suavização de bordas · 60 Hz"},
        {UI_REGULAR, UI_FONT_DISPLAY, 40, "MTF Recomp"},
    };
    for (unsigned i = 0; i < sizeof MENU / sizeof MENU[0]; i++) {
        UiStyle st = {MENU[i].size, MENU[i].w, 0, 0, UI_C_INK, MENU[i].font};
        ui_text(l, 1140, 870 + 56 * (float)i, MENU[i].s, &st);
    }
    UiStyle cut = {32, UI_REGULAR, 0, 0, UI_C_INK, UI_FONT_MENU};
    ui_text_fit(l, 1140, 1040, 300, "Shortened with an ellipsis", &cut, UI_LEFT);
    ui_clip(l, (UiRect){80, y + 30, 400, 60});
    UiStyle big = style(64, UI_BOLD, UI_C_WARN);
    ui_text(l, 80, y + 100, "Clipped text", &big);
    ui_clip_none(l);
    float x = 1140;
    for (uint32_t cp = 0xE0E0; cp <= 0xE0E3; cp++) x += ui_icon(l, x + 24, 520, cp, "nintendo", 0, NULL, 48, UI_C_SAND) + 16;
    x = 1140;
    for (uint32_t cp = 0xE0E0; cp <= 0xE0E3; cp++) x += ui_icon(l, x + 24, 600, cp, "xbox", 0, NULL, 48, UI_C_SAND) + 16;
    ui_icon(l, 1160, 680, 0, NULL, 0, "ENTER", 48, UI_C_SAND);
    UiStyle para = style(24, UI_REGULAR, UI_C_INK);
    ui_text_wrap(l, 1140, 740, 640, 34, 0,
                 "A paragraph wraps at spaces into this column, and anywhere between 漢字の文字 like these.", &para, 1);
}

int ui_render_golden(uint8_t *rgb, uint32_t w, uint32_t h, char *why, size_t cap) {
    if (!ui_fonts_open(why, cap)) return 0;
    ui_fonts_prefer(UI_FACE_STANDARD);
    backdrop(rgb, w, h);
    UiList l = {0};
    ui_list_begin(&l, w, h, 1.0f);
    ui_list_textures(&l, ui_atlas(), ui_image_sheet());
    golden_scene(&l);
    OvList v = ui_list_view(&l);
    ui_raster(&v, rgb, w, h, (uint64_t)w * 3);
    ui_list_free(&l);
    return 1;
}

// ---- the controller applet's screens: a request as a game sends one (2 to 4 players, its colours and texts)
int ui_render_applet(uint8_t *rgb, uint32_t w, uint32_t h, UiAppletSample sample, char *why, size_t cap) {
    if (!ui_fonts_open(why, cap)) return 0;
    ui_fonts_prefer(ui_strings_face());
    ControllerAppletView v = {.active = 1, .screen = sample == UI_SAMPLE_STRAP ? CONTROLLER_APPLET_STRAP_GUIDE : CONTROLLER_APPLET_SUPPORT,
                              .min = 2, .max = 4, .take_over = 1, .count = 2, .can_confirm = 1, .present = 0x3,
                              .family = {"Switch Pro Controller", "DualSense"}, .has_colors = 1,
                              .colors = {UI_RGBA(230, 60, 50, 255), UI_RGBA(40, 110, 230, 255),
                                         UI_RGBA(240, 200, 40, 255), UI_RGBA(60, 190, 90, 255)},
                              .has_explain = 1};
    snprintf(v.explain[0], sizeof v.explain[0], "Serves first");
    snprintf(v.explain[1], sizeof v.explain[1], "Plays the far court");
    if (sample == UI_SAMPLE_RECONNECT)
        v = (ControllerAppletView){.active = 1, .screen = CONTROLLER_APPLET_SUPPORT, .min = 1, .max = 1,
                                   .single = 1, .take_over = 1};
    UiAppletPrompts p = {"nintendo", 0, NULL, NULL};
    backdrop(rgb, w, h);
    UiList l = {0};
    ui_list_begin(&l, w, h, 1.0f);
    ui_list_textures(&l, ui_atlas(), ui_image_sheet());
    ui_applet_draw(&l, &v, &p);
    OvList ov = ui_list_view(&l);
    ui_raster(&ov, rgb, w, h, (uint64_t)w * 3);
    ui_list_free(&l);
    return 1;
}

// ---- the pages for the docs
typedef struct {
    const char *dir;
    uint8_t *rgb;
    UiList list;
    int written;
} Out;

// perf: the performance monitor's head over the menu (perf-monitor.md#over-the-menu), or NULL.
static void shot(Out *o, UiMenu *m, const char *name, const UiPerfStats *perf) {
    const uint32_t w = 1920, h = 1080;
    ui_menu_refresh(m, 0);
    if (!strcmp(name, "menu-players")) {   // illustrate local multiplayer without opening real devices
        static const char *const sample[4] = {"Xbox Wireless Controller", "DualSense", "Pro Controller", "Joy-Con"};
        for (int i = 0; i < INPUT_PLAYERS; i++) {
            InputSeat *s = &m->seats.seat[i];
            *s = (InputSeat){.occupied = 1, .movable = 1, .pressed = i == 2};
            snprintf(s->name, sizeof s->name, "%s", sample[i]);
        }
    }
    UiViewOptions vo = {.family = "keyboard", .pointer = !strcmp(name, "menu-pointer"), .mx = 300, .my = 188};
    for (int pass = 0; pass < 2; pass++) {   // twice: the first frame's scroll settles on the focus
        ui_list_begin(&o->list, w, h, 1.0f);
        ui_list_textures(&o->list, ui_atlas(), ui_image_sheet());
        ui_view_draw(&o->list, m, &vo);
    }
    if (perf) ui_perf_draw(&o->list, perf, UI_PERF_DEV, UI_PERF_TOP_RIGHT, 1);
    OvList v = ui_list_view(&o->list);
    backdrop(o->rgb, w, h);
    ui_raster(&v, o->rgb, w, h, (uint64_t)w * 3);
    char path[1200];
    snprintf(path, sizeof path, "%s/%s.png", o->dir, name);
    if (png_write_rgb(path, o->rgb, w, h, (uint64_t)w * 3)) o->written++;
}

static void open_page(UiMenu *m, const char *id) {
    const CfgTable *t = cfg_store_table(m->store);
    for (int p = 0; p < t->npages; p++)
        if (!strcmp(t->pages[p].id, id)) {
            m->level[m->depth++] = (UiLevel){p, -1, 0};
            ui_pages_opened(m);
            return;
        }
}

static int sample_capability(void *ctx) {
    (void)ctx;
    return 1;
}

static const char *sample_env(void *ctx, const char *name) {
    (void)ctx, (void)name;
    return NULL;
}

// Like the four controller examples, these are isolated examples for the manual, not a probe of this machine.
// doc: docs/dev/reference/ui.md#the-cpu-rasteriser
static void aa_pages(Out *o) {
    static const struct { const char *method, *name; CfgCapability cap; } samples[] = {
        {"dlss", "menu-dlaa", CFG_CAP_DLSS},
        {"fsr", "menu-fsr-native", CFG_CAP_FSR},
        {"xess", "menu-xess-native", CFG_CAP_XESS},
        {"off", "menu-aa-off", CFG_CAP_COUNT},
    };
    for (size_t i = 0; i < sizeof samples / sizeof *samples; i++) {
        const char *method = samples[i].method;
        CfgStore *s = cfg_store_new(&CFG_TABLE, &(CfgSources){.root = ".", .env = sample_env});
        if (!s) return;
        if (samples[i].cap != CFG_CAP_COUNT) {
            cfg_store_capability(s, samples[i].cap, sample_capability, NULL);
            cfg_store_capability(s, CFG_CAP_UPSCALE_AUTO, sample_capability, NULL);
        }
        cfg_store_override(s, cfg_store_find(s, "upscaler"), method, "menu sample");
        UiMenu m = {0};
        ui_menu_init(&m, s);
        for (int tab = 0; tab < m.ntabs; tab++)
            if (!strcmp(CFG_TABLE.pages[m.tabs[tab]].id, "graphics"))
                ui_menu_act(&m, (UiAct){UI_ACT_TAB, tab, 0}, 0);
        ui_menu_refresh(&m, 0);
        int row = cfg_menu_row(s, !strcmp(method, "off") ? "upscaler" : "upscale-quality");
        for (int j = 0; j < m.nitems; j++)
            if (m.items[j].kind == UI_IT_ROW && m.items[j].index == row) m.level[0].focus = j;
        shot(o, &m, samples[i].name, NULL);
        ui_menu_free(&m);
        cfg_store_free(s);
    }
}

int ui_render_pages(const char *dir, char *why, size_t cap) {
    if (!plat_mkdir_p(dir)) return snprintf(why, cap, "%s cannot be made", dir), -1;
    Out o = {dir, malloc((size_t)1920 * 1080 * 3), {0}, 0};
    if (!o.rgb) return snprintf(why, cap, "out of memory"), -1;
    uint8_t *g = malloc((size_t)UI_GOLDEN_W * UI_GOLDEN_H * 3);
    int ok = g && ui_render_golden(g, UI_GOLDEN_W, UI_GOLDEN_H, why, cap);
    if (ok) {
        char path[1200];
        snprintf(path, sizeof path, "%s/ui-golden.png", dir);
        o.written += png_write_rgb(path, g, UI_GOLDEN_W, UI_GOLDEN_H, (uint64_t)UI_GOLDEN_W * 3) != 0;
    }
    free(g);
    if (!ok) {
        free(o.rgb);
        return -1;
    }
    // the docs are in English; another language when menu-language names one (--menu-language=ja: its translation
    // seen without the game)
    const char *lang = cfg_str("menu-language");
    ui_strings_language(strcmp(lang, "auto") ? lang : "en");
    ui_fonts_prefer(ui_strings_face());
    UiMenu m = {0};
    ui_menu_init(&m, cfg_main());
    snprintf(m.about.version, sizeof m.about.version, "mtf-recomp v2, %s build", MTF_BUILD);
    snprintf(m.about.data_dir, sizeof m.about.data_dir, "<your data folder>");
    snprintf(m.about.settings, sizeof m.about.settings, "<your settings folder>/settings.toml");
    char name[96];
    for (int t = 0; t < m.ntabs; t++) {
        ui_menu_act(&m, (UiAct){UI_ACT_TAB, t, 0}, 0);
        const char *id = cfg_store_table(m.store)->pages[m.tabs[t]].id;
        snprintf(name, sizeof name, "menu-%s", id);
        shot(&o, &m, name, NULL);
        if (!strcmp(id, "interface")) {   // the monitor on, its row focused, and its line over the menu
            static UiPerfStats perf;
            int row = cfg_menu_row(m.store, "perf-monitor");
            ui_menu_set(&m, row, "dev", 0);
            for (int i = 0; i < 3; i++) ui_menu_act(&m, (UiAct){UI_ACT_DOWN, 0, 0}, 0);   // past the size and the title
            ui_perf_fixed_stats(&perf, UI_PERF_FRAMETIME);   // over the menu: the head, the frame time at most
            shot(&o, &m, "perf-over-menu", &perf);
            ui_menu_set(&m, row, "off", 0);   // the later pictures as without it
            ui_menu_act(&m, (UiAct){UI_ACT_TAB, t, 0}, 0);
        }
    }
    static const char *const LINKED[][2] = {{"controls", "players"}, {"controls", "keys"}, {"controls", "pad-buttons"}, {"game", "amiibo"},
                                            {"interface", "about"}};
    for (unsigned i = 0; i < sizeof LINKED / sizeof LINKED[0]; i++) {
        for (int t = 0; t < m.ntabs; t++)
            if (!strcmp(cfg_store_table(m.store)->pages[m.tabs[t]].id, LINKED[i][0])) ui_menu_act(&m, (UiAct){UI_ACT_TAB, t, 0}, 0);
        open_page(&m, LINKED[i][1]);
        snprintf(name, sizeof name, "menu-%s", LINKED[i][1]);
        shot(&o, &m, name, NULL);
    }
    ui_menu_act(&m, (UiAct){UI_ACT_TAB, 0, 0}, 0);
    shot(&o, &m, "menu-pointer", NULL);               // with the mouse: no hint bar, the row under it outlined
    ui_menu_act(&m, (UiAct){UI_ACT_ACCEPT, 0, 0}, 0);
    if (!m.list_open) ui_menu_act(&m, (UiAct){UI_ACT_DOWN, 0, 0}, 0), ui_menu_act(&m, (UiAct){UI_ACT_ACCEPT, 0, 0}, 0);
    shot(&o, &m, "menu-list", NULL);
    ui_menu_act(&m, (UiAct){UI_ACT_BACK, 0, 0}, 0);   // closes the list: a question does not open over it
    ui_menu_act(&m, (UiAct){UI_ACT_TAB, 0, 0}, 0);
    ui_menu_act(&m, (UiAct){UI_ACT_RESTORE_TAB, 0, 0}, 0);
    shot(&o, &m, "menu-dialog-restore", NULL);
    ui_menu_act(&m, (UiAct){UI_ACT_BACK, 0, 0}, 0);   // cancel
    ui_menu_set(&m, cfg_menu_row(m.store, "audio-output"), "stereo", 0);   // one change waiting for a restart
    ui_menu_act(&m, (UiAct){UI_ACT_BACK, 0, 0}, 0);
    shot(&o, &m, "menu-dialog-restart", NULL);
    ui_menu_free(&m);
    aa_pages(&o);
    ui_list_free(&o.list);
    static const char *const APPLET[UI_SAMPLE_COUNT] = {"applet-controllers", "applet-strap-guide", "applet-reconnect"};
    for (int k = 0; k < UI_SAMPLE_COUNT; k++) {
        char path[1200];
        snprintf(path, sizeof path, "%s/%s.png", dir, APPLET[k]);
        if (ui_render_applet(o.rgb, 1920, 1080, k, why, cap) && png_write_rgb(path, o.rgb, 1920, 1080, 1920ull * 3))
            o.written++;
    }
    free(o.rgb);
    int perf = ui_perf_render_pages(dir, why, cap);   // perf-golden.png, perf-<mode>.png
    return perf < 0 ? -1 : o.written + perf;
}
