// The Graphics tab's upscaling rows as the menu shows them (see ui_upscale.h).
// doc: docs/dev/reference/ui.md#the-upscaling-rows
#include "ui_upscale.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend/gfx_perf.h"
#include "backend/gfx_upscale.h"
#include "base/cfg.h"
#include "base/picture_shape.h"
#include "ui_strings.h"

static const char *const ENGINE[GFX_UPSCALER_COUNT] = {"dlss", "fsr", "xess"};   // the upscaler setting's values
static const char *const NAME[GFX_UPSCALER_COUNT] = {"DLSS", "FSR", "XeSS"};
static const char *const NATIVE[GFX_UPSCALER_COUNT] = {"DLAA", "FSR Native AA", "XeSS Native AA"};
enum { GAME_LINES = 1440 };   // the game's own picture, 2560 x 1440 (docs/user/graphics.md#the-picture)

// Only estimates until the provider's exact query answers, in GfxUpscaler order.
// doc: docs/dev/reference/ui.md#the-upscaling-rows
static const struct {
    const char *quality;
    float ratio[GFX_UPSCALER_COUNT];
} RATIO[] = {
    {"native", {1.f, 1.f, 1.f}},
    {"quality", {1 / 1.5f, 1 / 1.5f, 1 / 1.7f}},
    {"balanced", {0.58f, 1 / 1.7f, 0.5f}},
    {"performance", {0.5f, 0.5f, 1 / 2.3f}},
    {"ultra-performance", {1 / 3.f, 1 / 3.f, 1 / 3.f}},
};

static int engine_of(const char *value) {
    for (int e = 0; e < GFX_UPSCALER_COUNT; e++) {
        if (!strcmp(value, ENGINE[e])) return e;
        if (!strcmp(value, "auto")) {
            GfxUpscaleStatus st = {0};
            gfx_upscale()->status((GfxUpscaler)e, &st);
            if (st.preferred) return e;
        }
    }
    return -1;
}

static const char *row_id(UiMenu *m, int row) { return cfg_store_table(m->store)->rows[row].id; }

// This run's value of a setting (what the engines were started with), not a change waiting for a restart.
static const char *run_value(UiMenu *m, const char *key) {
    int i = cfg_store_find(m->store, key);
    return i >= 0 ? cfg_store_get(m->store, i) : "";
}

// The engine the Upscaler row shows (a change waiting for a restart included): the one Quality's sizes are for.
static int shown_engine(UiMenu *m) {
    CfgRowState st;
    cfg_menu_row_state(m->store, cfg_menu_row(m->store, "upscaler"), &st);
    return engine_of(st.value);
}

int ui_upscale_render_size(const char *engine, const char *quality, uint32_t out_w, uint32_t out_h, uint32_t *w,
                           uint32_t *h) {
    int e = engine_of(engine);
    *w = *h = 0;
    if (e < 0 || !out_w || !out_h) return 0;
    if (gfx_upscale()->render_size((GfxUpscaler)e, quality, out_w, out_h, w, h) && *w && *h) return 1;
    *w = *h = 0;
    for (size_t k = 0; k < sizeof RATIO / sizeof *RATIO; k++)
        if (!strcmp(RATIO[k].quality, quality)) {
            float r = RATIO[k].ratio[e];
            *w = (uint32_t)((float)out_w * r + 0.5f), *h = (uint32_t)((float)out_h * r + 0.5f);
        }
    return 0;
}

void ui_upscale_output(UiMenu *m, uint32_t *w, uint32_t *h) {
    GfxPerfCounters c = {0};
    CfgRowState output, shape;
    cfg_menu_row_state(m->store, cfg_menu_row(m->store, "output-lines"), &output);
    cfg_menu_row_state(m->store, cfg_menu_row(m->store, "aspect-ratio"), &shape);
    if (!output.pending_restart && !shape.pending_restart && gfx_perf()->counters(&c) && c.in_w && c.in_h) {
        *w = c.in_w, *h = c.in_h;
        return;
    }
    char *end;
    long lines = strtol(output.value, &end, 10);   // a number of lines, or game
    if (*end || lines < 1 || lines > 8640) lines = GAME_LINES;
    *h = (uint32_t)lines, *w = picture_shape_width(shape.value, (uint32_t)lines);
}

const char *ui_upscale_native_name(UiMenu *m) {
    int e = shown_engine(m);
    return e >= 0 ? NATIVE[e] : ui_str("setting.upscale-quality.choice.native");
}

int ui_upscale_value_text(UiMenu *m, int row, const char *label, char *out, size_t cap) {
    if (!strcmp(row_id(m, row), "upscaler")) {
        CfgRowState st;
        cfg_menu_row_state(m->store, row, &st);
        if (strcmp(st.value, "auto")) return 0;
        int e = engine_of("auto");
        if (e < 0) return 0;
        snprintf(out, cap, "%s (%s)", label, NAME[e]);
        return 1;
    }
    if (strcmp(row_id(m, row), "upscale-quality")) return 0;
    int e = shown_engine(m);
    if (e < 0) return 0;
    CfgRowState st;
    cfg_menu_row_state(m->store, row, &st);
    if (!strcmp(st.value, "native")) label = NATIVE[e];
    uint32_t ow, oh, w, h;
    ui_upscale_output(m, &ow, &oh);
    ui_upscale_render_size(ENGINE[e], st.value, ow, oh, &w, &h);
    if (!w || !h) return 0;
    char ws[16], hs[16];
    snprintf(ws, sizeof ws, "%u", w), snprintf(hs, sizeof hs, "%u", h);
    ui_strf(out, cap, "ui.upscale.size", "choice", label, "w", ws, "h", hs, NULL);
    return 1;
}

// What engine e is doing in this run, in the player's words: one of the states of vk-backend.md#the-upscaler-row.
static void engine_line(UiMenu *m, int e, char *out, size_t cap) {
    static const char *const WHY[] = {"ui.upscale.why.other", "ui.upscale.why.other", "ui.upscale.why.files",
                                      "ui.upscale.why.gpu", "ui.upscale.why.driver", "ui.upscale.why.system",
                                      "ui.upscale.why.other"};
    GfxUpscaleStatus st = {0};
    gfx_upscale()->status((GfxUpscaler)e, &st);
    int chosen = engine_of(run_value(m, "upscaler")) == e;
    char version[96], what[600], key[64];
    if (e == GFX_UPSCALER_DLSS && st.model) {
        char letter[2] = {(char)toupper((unsigned char)st.model), 0};
        ui_strf(version, sizeof version, "ui.upscale.model", "model", letter, NULL);
    } else if (e == GFX_UPSCALER_DLSS) {
        snprintf(version, sizeof version, "%s", ui_str("ui.upscale.model.default"));
    } else {
        snprintf(version, sizeof version, "%s", st.version[0] ? st.version : NAME[e]);
    }
    switch (st.state) {
    case GFX_UPSCALE_CHECKING:
        snprintf(what, sizeof what, "%s", ui_str("ui.upscale.checking"));
        break;
    case GFX_UPSCALE_READY:
        snprintf(key, sizeof key, "%s", st.drawing ? "ui.upscale.running" : chosen ? "ui.upscale.waiting"
                                                                                    : "ui.upscale.ready");
        ui_strf(what, sizeof what, key, "version", version, NULL);
        break;
    case GFX_UPSCALE_REFUSED:
        if (st.why == GFX_UPSCALE_WHY_NOT_INSTALLED) {
            snprintf(key, sizeof key, "ui.upscale.not-installed.%s", ENGINE[e]);
            snprintf(what, sizeof what, "%s", ui_str(key));
        } else {
            unsigned w = (unsigned)st.why < sizeof WHY / sizeof *WHY ? (unsigned)st.why : 0;
            ui_strf(what, sizeof what, "ui.upscale.refused", "why", ui_str(WHY[w]), NULL);
        }
        if (chosen) {
            size_t n = strlen(what);
            snprintf(what + n, sizeof what - n, " %s", ui_str("ui.upscale.fallback"));
        }
        break;
    default:
        snprintf(what, sizeof what, "%s", ui_str("ui.upscale.unchecked"));
        break;
    }
    ui_strf(out, cap, "ui.upscale.line", "engine", NAME[e], "status", what, NULL);
}

int ui_upscale_value_help(UiMenu *m, int row, char *out, size_t cap) {
    const char *id = row_id(m, row);
    if (!strcmp(id, "upscale-quality")) {
        CfgRowState st;
        cfg_menu_row_state(m->store, row, &st);
        int e = shown_engine(m);
        if (e < 0 || strcmp(st.value, "native")) return 0;
        char key[64];
        snprintf(key, sizeof key, "ui.upscale.native.%s", ENGINE[e]);
        snprintf(out, cap, "%s", ui_str(key));
        return 1;
    }
    if (strcmp(id, "upscaler")) return 0;
    int lines = 0;
    for (int e = 0; e < GFX_UPSCALER_COUNT; e++) {
        if (!cfg_menu_offered(m->store, row, ENGINE[e])) continue;
        char line[700];
        engine_line(m, e, line, sizeof line);
        if (!cap) return 0;
        size_t n = strlen(out);
        snprintf(out + n, cap - n, "%s%s", n ? (lines ? "\n" : "\n\n") : "", line);
        lines++;
    }
    return 1;
}

// A successful scene always carries both rectangles. Menus and refused frames use their original filter readout.
// doc: docs/dev/reference/perf-monitor.md#what-each-number-means
int ui_upscale_frame(char *out, size_t cap) {
    for (int e = 0; e < GFX_UPSCALER_COUNT; e++) {
        GfxUpscaleStatus st = {0};
        gfx_upscale()->status((GfxUpscaler)e, &st);
        if (!st.drawing || !st.render_w || !st.render_h || !st.output_w || !st.output_h) continue;
        const char *neural = st.neural ? " + DLSS 5" : "";
        if (st.render_w == st.output_w && st.render_h == st.output_h)
            snprintf(out, cap, "%s%s · %u × %u", NATIVE[e], neural, st.render_w, st.render_h);
        else
            snprintf(out, cap, "%s%s · %u × %u → %u × %u", NAME[e], neural, st.render_w, st.render_h, st.output_w, st.output_h);
        return 1;
    }
    return 0;
}

// doc: docs/dev/reference/perf-monitor.md#what-each-number-means
const char *ui_upscale_waiting(void) {
    int e = engine_of(cfg_str("upscaler"));
    GfxUpscaleStatus st = {0};
    if (e < 0) return NULL;
    gfx_upscale()->status((GfxUpscaler)e, &st);
    if (st.state != GFX_UPSCALE_READY || st.drawing) return NULL;
    return strcmp(cfg_str("upscale-quality"), "native") ? NAME[e] : NATIVE[e];
}
