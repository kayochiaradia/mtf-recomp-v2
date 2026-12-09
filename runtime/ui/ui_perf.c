// The performance monitor's view (see ui_perf.h). doc: docs/dev/reference/perf-monitor.md#how-it-looks
#include "ui_perf.h"

#include <stdio.h>
#include <string.h>

#include "ui_strings.h"
#include "ui_text.h"
#include "ui_theme.h"

#define DASH "\xe2\x80\x93"   // U+2013: no number yet
#define ROWS 8
static const float WIDTH[UI_PERF_MODES] = {0, 0, 282, 372, 480};   // fps: as wide as its text

static UiStyle style(float size, UiWeight w, float track, int upper, uint32_t rgba) {
    return (UiStyle){size, w, track, upper, rgba};
}

// v with `digits` decimals and the menu language's decimal mark (ui.perf.decimal: "." in English, "," in Portuguese).
static char *num(char *out, size_t n, double v, int digits) {
    snprintf(out, n, "%.*f", digits, v);
    const char *mark = ui_str("ui.perf.decimal");
    char *dot = strchr(out, '.');
    if (dot && mark[0] && !mark[1]) *dot = mark[0];
    return out;
}

static char *gib(char *out, size_t n, uint64_t bytes) { return num(out, n, (double)bytes / 1073741824.0, 1); }

// The frame rate's colour against the console's 60: the ball's lime from 57 (95 %), amber from 40 (2/3), else flame.
static uint32_t rate_colour(const UiPerfStats *s) {
    if (!s->have) return UI_C_FAINT;
    return s->fps >= 57.0f ? UI_C_BALL : s->fps >= 40.0f ? UI_C_AMBER : UI_C_FLAME1;
}

// A frame time's colour: on the 60 Hz pace (up to 20 ms, the present's own jitter), one slot missed (up to two
// slots), more.
static uint32_t time_colour(float ms) { return ms <= 20.0f ? UI_C_BALL : ms <= 34.5f ? UI_C_AMBER : UI_C_FLAME1; }

static UiStyle big_style(const UiPerfStats *s) { return style(UI_PERF_BIG, UI_EXTRABOLD, 0, 0, rate_colour(s)); }
static UiStyle unit_style(void) { return style(UI_PERF_UNIT, UI_BOLD, 2.0f, 1, UI_C_DIM); }

// ---- the plate's parts, top to bottom
static void top_row(UiList *l, float x, float y, float w, const UiPerfStats *s, UiPerfMode mode, float col) {
    UiStyle big = big_style(s), unit = unit_style();
    float base = y + 41.0f;
    char t[32], u[32];
    if (s->have) snprintf(t, sizeof t, "%.0f", s->fps > 999.0f ? 999.0f : s->fps);
    else snprintf(t, sizeof t, DASH);
    ui_text(l, x + col - ui_text_width(l, t, &big), base, t, &big);
    ui_text(l, x + col + 8.0f, base, "FPS", &unit);
    if (mode < UI_PERF_FRAMETIME) return;
    UiStyle ms = style(UI_PERF_MS, UI_SEMIBOLD, 0, 0, s->have ? UI_C_TEXT : UI_C_FAINT);
    UiStyle msu = style(UI_PERF_UNIT, UI_BOLD, 0, 0, UI_C_DIM);
    if (s->have) num(u, sizeof u, s->frame_ms > 9999.0f ? 9999.0f : s->frame_ms, 1);
    else snprintf(u, sizeof u, DASH);
    float uw = ui_text_width(l, "ms", &msu);
    ui_text(l, x + w - uw, base, "ms", &msu);
    ui_text(l, x + w - uw - 5.0f - ui_text_width(l, u, &ms), base, u, &ms);
}

static void lows_row(UiList *l, float x, float y, float w, const UiPerfStats *s) {
    float cy = y + UI_PERF_LOWS_H * 0.5f;
    UiStyle lab = style(UI_PERF_LABEL, UI_BOLD, UI_PERF_LABEL_TRACK, 1, UI_C_DIM);
    UiStyle val = style(UI_PERF_VALUE, UI_SEMIBOLD, 0, 0, UI_C_TEXT);
    if (!s->have) {
        val.rgba = UI_C_DIM;
        ui_text(l, x, ui_baseline_centred(cy, &val), ui_str("ui.perf.waiting"), &val);
        return;
    }
    static const char *const KEYS[2] = {"ui.perf.low1", "ui.perf.low01"};
    const float v[2] = {s->low1_ms, s->low01_ms};
    for (int i = 0; i < 2; i++) {
        float cx = x + (float)i * w * 0.5f;
        float lw = ui_text(l, cx, ui_baseline_centred(cy, &lab), ui_str(KEYS[i]), &lab);
        char t[32], text[48];
        if (v[i] >= 0) snprintf(text, sizeof text, "%s ms", num(t, sizeof t, v[i], 1));
        else snprintf(text, sizeof text, DASH);
        ui_text(l, cx + lw + 6.0f, ui_baseline_centred(cy, &val), text, &val);
    }
}

// The last four seconds, now at the right: each frame a bar from its previous present to its own, as tall as its
// time; the dashed line is the 60 Hz pace; a bar past the top is cut and marked there. Full: the GPU's time of each
// frame as a blue trace, and a tick under the chart where pipelines were made.
static void chart(UiList *l, UiRect r, const UiPerfStats *s, int full) {
    ui_rect(l, r, UI_C_PERF_CHART);
    float top = s->top_ms > 0 ? s->top_ms : 25.0f, k = r.h / top;
    ui_clip(l, r);
    for (int i = 0; i < s->nbars; i++) {
        const UiPerfBar *b = &s->bars[i];
        float xa = r.x + r.w * (1.0f - b->x0 / UI_PERF_GRAPH_S), xb = r.x + r.w * (1.0f - b->x1 / UI_PERF_GRAPH_S);
        float h = (b->ms < top ? b->ms : top) * k;
        ui_rect(l, (UiRect){xa, r.y + r.h - h, xb - xa, h}, ui_alpha(time_colour(b->ms), 0.85f));
        if (b->ms > top) ui_rect(l, (UiRect){xa, r.y, xb - xa, 3.0f}, UI_C_FLAME1);
    }
    for (int i = 0; full && i < s->nbars; i++) {
        const UiPerfBar *b = &s->bars[i];
        if (b->gpu_ms < 0) continue;
        float xa = r.x + r.w * (1.0f - b->x0 / UI_PERF_GRAPH_S), xb = r.x + r.w * (1.0f - b->x1 / UI_PERF_GRAPH_S);
        float y = r.y + r.h - (b->gpu_ms < top ? b->gpu_ms : top) * k;
        ui_rect(l, (UiRect){xa, y - 1.0f, xb - xa, 2.0f}, UI_C_PERF_GPU);
    }
    float pace = r.y + r.h - UI_PERF_TARGET_MS * k;   // light over the dark chart, a dark edge over the bars
    for (float x = r.x; x < r.x + r.w; x += 8.0f) {
        ui_rect(l, (UiRect){x, pace - 1.0f, 5.0f, 1.0f}, UI_C_PERF_PACE);
        ui_rect(l, (UiRect){x, pace, 5.0f, 1.5f}, UI_C_PERF_PACE_EDGE);
    }
    ui_clip_none(l);
    UiStyle lab = style(UI_PERF_LABEL, UI_REGULAR, 0, 0, UI_C_DIM);
    char t[32], text[48];
    snprintf(text, sizeof text, "%s ms", num(t, sizeof t, top, top < 100 ? 1 : 0));
    ui_text(l, r.x + 5.0f, r.y + 12.0f, text, &lab);
    for (int i = 0; full && i < s->nticks; i++) {
        float x = r.x + r.w * (1.0f - s->ticks[i] / UI_PERF_GRAPH_S);
        ui_rect(l, (UiRect){x - 1.0f, r.y + r.h + 2.0f, 2.0f, 5.0f}, UI_C_FLAME2);
    }
}

static void legend(UiList *l, float x, float y) {
    float cy = y + UI_PERF_LEGEND_H * 0.5f;
    UiStyle st = style(UI_PERF_LABEL, UI_REGULAR, 0, 0, UI_C_DIM);
    float base = ui_baseline_centred(cy, &st);
    ui_rect(l, (UiRect){x, cy - 5.0f, 7.0f, 10.0f}, UI_C_BALL);
    x += 12.0f, x += ui_text(l, x, base, ui_str("ui.perf.legend.frame"), &st) + 14.0f;
    ui_rect(l, (UiRect){x, cy - 1.0f, 12.0f, 2.0f}, UI_C_PERF_GPU);
    x += 17.0f, x += ui_text(l, x, base, "GPU", &st) + 14.0f;
    ui_rect(l, (UiRect){x, cy - 4.0f, 2.0f, 8.0f}, UI_C_FLAME2);
    x += 7.0f, x += ui_text(l, x, base, ui_str("ui.perf.legend.pipeline"), &st) + 14.0f;
    for (int k = 0; k < 3; k++) ui_rect(l, (UiRect){x + 6.0f * (float)k, cy, 3.0f, 1.0f}, UI_C_PERF_PACE);
    ui_text(l, x + 20.0f, base, "60 Hz", &st);
}

static UiStyle label_style(void) { return style(UI_PERF_LABEL, UI_BOLD, UI_PERF_LABEL_TRACK, 1, UI_C_DIM); }

// label_w: the label column, as wide as the language's longest label needs (at least UI_PERF_ROW_LABEL_W).
static void row(UiList *l, float x, float y, float label_w, const char *label, const char *value) {
    float cy = y + UI_PERF_ROW_H * 0.5f;
    UiStyle lab = label_style();
    UiStyle val = style(UI_PERF_VALUE, UI_REGULAR, 0, 0, UI_C_TEXT);
    ui_text(l, x, ui_baseline_centred(cy, &lab), label, &lab);
    ui_text(l, x + label_w, ui_baseline_centred(cy, &val), value, &val);
}

static void per_frame(char *v, size_t n, float ms, const char *none) {
    char t[32];
    if (ms >= 0) ui_strf(v, n, "ui.perf.per_frame", "ms", num(t, sizeof t, ms, 1), NULL);
    else snprintf(v, n, "%s", ui_str(none));
}

// The machine lines (twice a second): what each means is in perf-monitor.md#what-each-number-means.
static void rows(UiList *l, float x, float y, const UiPerfStats *s) {
    char v[256], a[32], b[32], c[32];
    const char *label[ROWS] = {"GPU",       ui_str("ui.perf.row.thread"), ui_str("ui.perf.row.process"),
                               ui_str("ui.perf.row.threads"), "Pipelines", "RAM", "VRAM", ui_str("ui.perf.row.window")};
    UiStyle lab = label_style();
    float lw = UI_PERF_ROW_LABEL_W;
    for (int i = 0; i < ROWS; i++) {
        float w = ui_text_width(l, label[i], &lab) + 12.0f;
        if (w > lw) lw = w;
    }
    per_frame(v, sizeof v, s->gpu_ms, "ui.perf.not_measured");
    row(l, x, y, lw, label[0], v), y += UI_PERF_ROW_H;
    per_frame(v, sizeof v, s->thread_ms, "ui.perf.several_threads");
    row(l, x, y, lw, label[1], v), y += UI_PERF_ROW_H;
    snprintf(b, sizeof b, "%.0f", s->cpus ? s->cores / (float)s->cpus * 100.0f : 0.0f);
    snprintf(c, sizeof c, "%u", s->cpus);
    ui_strf(v, sizeof v, "ui.perf.process", "cores", num(a, sizeof a, s->cores, 1), "pct", b, "n", c, NULL);
    row(l, x, y, lw, label[2], v), y += UI_PERF_ROW_H;
    size_t n = 0;
    v[0] = 0;
    for (int i = 0; i < s->nthreads && n < sizeof v; i++)
        n += (size_t)snprintf(v + n, sizeof v - n, "%s%s %.0f%%", i ? " · " : "",
                              s->threads[i].name[0] ? s->threads[i].name : ui_str("ui.perf.others"), s->threads[i].pct);
    if (!s->nthreads) snprintf(v, sizeof v, "%s", ui_str("ui.perf.measuring"));
    row(l, x, y, lw, label[3], v), y += UI_PERF_ROW_H;
    snprintf(a, sizeof a, "%u", s->pipes_recent);
    snprintf(b, sizeof b, "%llu", (unsigned long long)s->pipes_total);
    ui_strf(v, sizeof v, "ui.perf.pipelines", "recent", a, "total", b, NULL);
    row(l, x, y, lw, label[4], v), y += UI_PERF_ROW_H;
    if (s->ram_known)
        ui_strf(v, sizeof v, "ui.perf.ram", "game", gib(a, sizeof a, s->ram_game), "used", gib(b, sizeof b, s->ram_used),
                "total", gib(c, sizeof c, s->ram_total), NULL);
    else snprintf(v, sizeof v, "%s", ui_str("ui.perf.not_told"));
    row(l, x, y, lw, label[5], v), y += UI_PERF_ROW_H;
    if (s->vram_known)
        ui_strf(v, sizeof v, "ui.perf.vram", "used", gib(a, sizeof a, s->vram_used), "budget",
                gib(b, sizeof b, s->vram_budget), NULL);
    else snprintf(v, sizeof v, "%s", ui_str("ui.perf.not_told"));
    row(l, x, y, lw, label[6], v), y += UI_PERF_ROW_H;
    snprintf(a, sizeof a, "%u", s->win_w);
    snprintf(b, sizeof b, "%u", s->win_h);
    ui_strf(v, sizeof v, "ui.perf.window", "w", a, "h", b, "vsync",
            ui_str(s->vsync ? "ui.perf.vsync.on" : "ui.perf.vsync.off"), NULL);
    row(l, x, y, lw, label[7], v);
}

static float height(UiPerfMode mode) {
    float h = 2.0f * UI_PERF_PAD + UI_PERF_TOP_H;
    if (mode >= UI_PERF_FRAMETIME) h += UI_PERF_LOWS_H;
    if (mode >= UI_PERF_GRAPH) h += 10.0f + UI_PERF_CHART_H;
    if (mode == UI_PERF_FULL) h += 8.0f + UI_PERF_LEGEND_H + ROWS * UI_PERF_ROW_H + 8.0f + 2.0f * UI_PERF_FOOT_H;
    return h;
}

// ---- over the open menu: one line in the band between the window's edge and the menu's header or footer
static void line(UiList *l, const UiPerfStats *s, UiPerfMode mode, UiPerfCorner c) {
    UiRect sc = ui_screen(l);
    UiStyle rate = style(UI_PERF_LINE_SIZE, UI_EXTRABOLD, 0, 0, rate_colour(s));
    UiStyle rest = style(UI_PERF_LINE_SIZE, UI_BOLD, 0.6f, 0, UI_C_DIM);
    char a[32], b[96], t[32];
    if (s->have) snprintf(a, sizeof a, "%.0f", s->fps > 999.0f ? 999.0f : s->fps);
    else snprintf(a, sizeof a, DASH);
    if (mode >= UI_PERF_FRAMETIME)
        snprintf(b, sizeof b, " FPS · %s ms", s->have ? num(t, sizeof t, s->frame_ms, 1) : DASH);
    else snprintf(b, sizeof b, " FPS");
    float wa = ui_text_width(l, a, &rate), w = wa + ui_text_width(l, b, &rest);
    int top = c == UI_PERF_TOP_LEFT || c == UI_PERF_TOP_RIGHT, left = c == UI_PERF_TOP_LEFT || c == UI_PERF_BOTTOM_LEFT;
    float cy = top ? sc.y + UI_HEAD_TOP * 0.5f : sc.y + sc.h - UI_FOOT_BOTTOM * 0.5f;
    float x = left ? sc.x + UI_PAD_X : sc.x + sc.w - UI_PAD_X - w;
    ui_round_rect(l, (UiRect){x - 10.0f, cy - 11.0f, w + 20.0f, 22.0f}, 11.0f, UI_C_PERF_PILL);
    float base = ui_baseline_centred(cy, &rest);
    ui_text(l, x, base, a, &rate);
    ui_text(l, x + wa, base, b, &rest);
}

// The number's column: three digits of the big style (its colour does not change a width).
static float number_col(UiList *l) {
    UiStyle big = style(UI_PERF_BIG, UI_EXTRABOLD, 0, 0, UI_C_TEXT);
    return ui_text_width(l, "000", &big);
}

UiRect ui_perf_rect(UiList *l, UiPerfMode mode, UiPerfCorner corner) {
    if (mode <= UI_PERF_OFF || mode >= UI_PERF_MODES) return (UiRect){0, 0, 0, 0};
    UiStyle unit = unit_style();
    float w = mode == UI_PERF_FPS ? 2.0f * UI_PERF_PAD + number_col(l) + 8.0f + ui_text_width(l, "FPS", &unit)
                                  : WIDTH[mode];
    float h = height(mode);
    UiRect sc = ui_screen(l);   // the whole window, past the 16:9 area on a wider or taller one
    int top = corner == UI_PERF_TOP_LEFT || corner == UI_PERF_TOP_RIGHT;
    int left = corner == UI_PERF_TOP_LEFT || corner == UI_PERF_BOTTOM_LEFT;
    return (UiRect){left ? sc.x + UI_PERF_MARGIN : sc.x + sc.w - UI_PERF_MARGIN - w,
                    top ? sc.y + UI_PERF_MARGIN : sc.y + sc.h - UI_PERF_MARGIN - h, w, h};
}

void ui_perf_draw(UiList *l, const UiPerfStats *s, UiPerfMode mode, UiPerfCorner corner, int over_menu) {
    if (mode <= UI_PERF_OFF || mode >= UI_PERF_MODES) return;
    if (over_menu) {
        line(l, s, mode, corner);
        return;
    }
    float col = number_col(l);
    UiRect r = ui_perf_rect(l, mode, corner);
    float w = r.w;
    ui_round_rect(l, r, UI_PERF_RADIUS, UI_C_PERF_PLATE);
    float x = r.x + UI_PERF_PAD, y = r.y + UI_PERF_PAD, cw = w - 2.0f * UI_PERF_PAD;
    top_row(l, x, y, cw, s, mode, col);
    y += UI_PERF_TOP_H;
    if (mode >= UI_PERF_FRAMETIME) lows_row(l, x, y, cw, s), y += UI_PERF_LOWS_H;
    if (mode >= UI_PERF_GRAPH) {
        y += 10.0f;
        chart(l, (UiRect){x, y, cw, UI_PERF_CHART_H}, s, mode == UI_PERF_FULL);
        y += UI_PERF_CHART_H;
    }
    if (mode != UI_PERF_FULL) return;
    y += 8.0f;
    legend(l, x, y);
    y += UI_PERF_LEGEND_H;
    ui_clip(l, (UiRect){x, r.y, cw, r.h});   // a long value is cut at the plate's padding
    rows(l, x, y, s);
    y += ROWS * UI_PERF_ROW_H + 8.0f;
    UiStyle foot = style(UI_PERF_FOOT_SIZE, UI_REGULAR, 0, 0, UI_C_FAINT);
    const char *lines[2] = {s->version, s->gpu};
    for (int i = 0; i < 2; i++, y += UI_PERF_FOOT_H)
        if (lines[i] && lines[i][0]) ui_text(l, x, ui_baseline_centred(y + UI_PERF_FOOT_H * 0.5f, &foot), lines[i], &foot);
    ui_clip_none(l);
}
