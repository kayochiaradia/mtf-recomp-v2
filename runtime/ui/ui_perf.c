// The performance monitor's view (see ui_perf.h): Longshot's FPS counter's layout, drawn with our own code on our own
// numbers. Every length is in points (Longshot's sizes), a point ui_perf_point virtual units; the column is laid out
// as its plan does it (docs/research/perf-monitor-longshot.md). doc: docs/dev/reference/perf-monitor.md#how-it-looks
#include "ui_perf.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui_frame.h"
#include "ui_strings.h"
#include "ui_text.h"
#include "ui_theme.h"

// Sizes in points: the number, the small texts, the labels, a head row, a body line, the graph's height; the graph's
// width (wider from the Breakdown on).
#define BIG 28.0f
#define SMALL 13.0f
#define LABEL 12.0f
#define ROW 17.0f
#define LH 16.0f
#define GH 50.0f
#define LANE 30.0f   // the render thread's lane under the graph, LANE_GAP below it
#define LANE_GAP 6.0f
#define GRAPH_W 208.0f
#define GRAPH_W_WIDE 280.0f
#define FOOTER_MAX 8

static const float UNIT[3] = {0.78f, 0.9f, 1.2f};   // a 720-line window's pixels a point at each menu size
// The parts of a frame (frame_parts.h) as the graph stacks them and the legend lists them.
typedef struct { const char *key; uint32_t rgba; int waits; } PartLook;
static const PartLook PART[FRAME_PARTS] = {
    [FRAME_GAME] = {"ui.perf.game", UI_HEX(0x60a0e8, 255), 0},
    [FRAME_RENDERER] = {"ui.perf.renderer", UI_HEX(0xa0c8f5, 255), 0},
    [FRAME_WAIT_THREADS] = {"ui.perf.wait.threads", UI_HEX(0x386cc4, 255), 1},
    [FRAME_WAIT_RENDER] = {"ui.perf.render_thread", UI_HEX(0xa884e6, 255), 1},
    [FRAME_WAIT_GPU] = {"ui.perf.wait.gpu", UI_HEX(0xe8483c, 255), 1},
    [FRAME_PACING] = {"ui.perf.pacing", UI_HEX(0x787878, 255), 0}};
static const PartLook REPLAY[REPLAY_PARTS] = {
    [REPLAY_WORK] = {"ui.perf.recording", UI_HEX(0xa884e6, 255), 0},
    [REPLAY_SLOT] = {"ui.perf.wait.slot", UI_HEX(0xe8483c, 255), 1},
    [REPLAY_IDLE] = {"ui.perf.idle", UI_HEX(0x6e6e6e, 255), 0}};
static const uint32_t GRADE[3] = {UI_C_PERF_GREEN, UI_C_PERF_AMBER, UI_C_PERF_RED};

enum { START, END, CENTRE };
enum { SOFT_OUTLINE, RING_OUTLINE };

// ---- the scale
float ui_perf_point(const UiList *l) { return (float)l->h / 720.0f * UNIT[ui_frame_size(l)] / l->scale; }

float ui_perf_margin(const UiList *l) { return ui_frame_margin(l); }

// Longshot's room over the head: the number's glyph tops and outline may pass the column's top by that much.
float ui_perf_room(const UiList *l) {
    float s = ui_perf_point(l) * l->scale;
    return ceilf(0.15f * BIG * s + 2.0f * s) / l->scale;
}

// ---- outlined texts with even digits
static UiStyle bold(float size, uint32_t rgba) { return (UiStyle){size, UI_BOLD, 0, 0, rgba, UI_FONT_STANDARD}; }

// The widest digit's advance at a size: each digit is drawn centred in a cell that wide (the number never shifts).
static float digit_cell(const UiList *l, float size) {
    static struct { float size, scale, cell; } kept[4];
    static int next;
    for (int i = 0; i < 4; i++)
        if (kept[i].size == size && kept[i].scale == l->scale) return kept[i].cell;
    UiStyle st = bold(size, 0);
    float w = 0;
    for (char d = '0'; d <= '9'; d++) {
        char t[2] = {d, 0};
        float k = ui_text_width(l, t, &st);
        w = k > w ? k : w;
    }
    kept[next].size = size, kept[next].scale = l->scale, kept[next].cell = w, next = (next + 1) % 4;
    return w;
}

static int digit(char c) { return c >= '0' && c <= '9'; }

// The text drawn from x on baseline y (draw 0: measured only): each digit in its cell, the runs between as they are.
static float pieces(UiList *l, float x, float y, const char *t, const UiStyle *st, int draw) {
    float cell = digit_cell(l, st->size), x0 = x;
    char run[128];
    for (const char *p = t; *p;) {
        if (digit(*p)) {
            char d[2] = {*p++, 0};
            if (draw) ui_text(l, x + (cell - ui_text_width(l, d, st)) * 0.5f, y, d, st);
            x += cell;
            continue;
        }
        size_t n = 0;
        while (p[n] && !digit(p[n]) && n + 1 < sizeof run) n++;
        memcpy(run, p, n), run[n] = 0, p += n;
        x += draw ? ui_text(l, x, y, run, st) : ui_text_width(l, run, st);
    }
    return x - x0;
}

static float text_width(UiList *l, const char *t, float size) {
    UiStyle st = bold(size, 0);
    return pieces(l, 0, 0, t, &st, 0);
}

static UiPerfText *g_rec;   // the self-tests' record of the texts drawn (ui_perf_texts_record)
static int g_rec_cap, *g_rec_n;

void ui_perf_texts_record(UiPerfText *out, int cap, int *n) {
    g_rec = out, g_rec_cap = cap, g_rec_n = n;
    if (n) *n = 0;
}

// A text with its em box's top at `top`, aligned at x, outlined: RING_OUTLINE eight near-black copies a step o round
// it (the number and "FPS"); SOFT_OUTLINE four black copies 0.8 o off diagonally and a drop copy o down, their alpha
// by the text's. Returns its width.
static float say(UiList *l, float o, float x, float top, const char *t, float size, uint32_t rgba, int ring, int align) {
    UiStyle st = bold(size, rgba);
    float w = pieces(l, 0, 0, t, &st, 0), y = top + ui_font_ascent(UI_FONT_STANDARD, size);
    x = align == END ? x - w : align == CENTRE ? x - w * 0.5f : x;
    if (g_rec && *g_rec_n < g_rec_cap) {
        UiPerfText *r = &g_rec[(*g_rec_n)++];
        *r = (UiPerfText){x, top, w, size, {0}};
        snprintf(r->text, sizeof r->text, "%s", t);
    }
    if (ring) {
        UiStyle sh = bold(size, UI_C_PERF_RING);
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
                if (dx || dy) pieces(l, x + (float)dx * o, y + (float)dy * o, t, &sh, 1);
    } else {
        float a = (float)(rgba >> 24) < 200.0f ? 200.0f : (float)(rgba >> 24), d = 0.8f * o;
        UiStyle drop = bold(size, UI_RGBA(0, 0, 0, (uint32_t)lroundf(a * 210.0f / 255.0f)));
        UiStyle faint = bold(size, UI_RGBA(0, 0, 0, (uint32_t)lroundf(a * 160.0f / 255.0f)));
        pieces(l, x, y + o, t, &drop, 1);
        for (int k = 0; k < 4; k++) pieces(l, x + (k & 1 ? d : -d), y + (k & 2 ? d : -d), t, &faint, 1);
    }
    pieces(l, x, y, t, &st, 1);
    return w;
}

// "16.7 ms", "120 ms" from 100
static void ms_text(char *b, size_t n, float ms) { snprintf(b, n, ms >= 100 ? "%.0f ms" : "%.1f ms", ms); }

// The Breakdown's rows: the parts under one "Waiting on"; the render thread's heading, its parts and their "Waiting
// on"; the GPU's heading, its time and the time to the display.
enum { FRAME_ROWS = FRAME_PARTS + 1, REPLAY_ROWS = REPLAY_PARTS + 2, GPU_ROWS = 3 };

// ---- the plan: the column's sizes and where it is
typedef struct {
    float s, o, px, lh;     // a point, the outline's step (a point, a pixel at least), a pixel, a body line
    int level, left;
    int lane;               // the render thread's lane and rows: shown where the window has room for them
    float gw;               // the graph's width
    float head, graph, body;
    float w;                // the column's width
    float x, r, top;        // its left and right edges; its top (the number's em top)
    int nfoot;
    const char *foot[FOOTER_MAX];
    int ndev;
    int dev[UI_PERF_DEV_LINES][2];   // the Dev grid's rows: [a, b]; b -1 a row of its own, -2 the left half alone
    int counts_apart;                // the Breakdown's two counts on rows of their own (one does not fit its half)
} Plan;

// The Dev lines' names: text keys, in the menu's language (perf-monitor.md#what-it-shows).
static const char *const DEV_KEY[UI_PERF_DEV_LINES] = {
    "ui.perf.dev.vram",    "ui.perf.dev.textures",   "ui.perf.dev.draws",       "ui.perf.dev.dispatches",
    "ui.perf.dev.passes",  "ui.perf.dev.skipped",    "ui.perf.dev.uploads",     "ui.perf.dev.pipelines",
    "ui.perf.dev.write_backs", "ui.perf.dev.ram",    "ui.perf.dev.cpu",
    "ui.perf.dev.slot_waits", "ui.perf.dev.submits"};
#define DEV_NAME(i) ui_str(DEV_KEY[i])
enum { DEV_ALONE = 3 };   // VRAM, then the PC's RAM and CPU: rows of their own (as Longshot's NR VRAM under VRAM)
static const int DEV_TOP[DEV_ALONE] = {0, UI_PERF_DEV_RAM, UI_PERF_DEV_CPU};
static const int DEV_GRID[UI_PERF_DEV_LINES - DEV_ALONE] = {
    1, 6, 2, 3, 4, 5, UI_PERF_DEV_SLOTS, UI_PERF_DEV_SUBMITS, UI_PERF_DEV_WRITES, 7};   // then pairs
static int g_wide[UI_PERF_DEV_LINES];   // a Dev line that went wide stays wide until it fits with room to spare

static float whole(const Plan *p, float v) { return ceilf(v / p->px - 1e-3f) * p->px; }   // up to a whole pixel

// The Breakdown's counts as shown: pipelines built and draws left out in the graph's 4 s ("-": not kept).
static void counts_text(const UiPerfStats *s, char built[16], char left[16]) {
    snprintf(built, 16, "%u", s->pipelines_built);
    if (s->counts_known) snprintf(left, 16, "%u", s->left_out);
    else snprintf(left, 16, "-");
}

// Longshot puts the two counts side by side, each in half the graph's width; a label and its value that do not fit
// their half (long translations or a pair of five-digit counts) take a row each,
// and stay so until both fit with room to spare, so the column does not jump as the counts change (2026-12-10: the
// value was drawn over the label). doc: docs/dev/reference/perf-monitor.md#how-it-looks
static int g_counts_apart;

void ui_perf_layout_forget(void) {
    memset(g_wide, 0, sizeof g_wide);
    g_counts_apart = 0;
}
static int counts_apart(UiList *l, const Plan *p, const UiPerfStats *s) {
    char v[2][16];
    counts_text(s, v[0], v[1]);
    const char *name[2] = {ui_str("ui.perf.pipelines_built"), ui_str("ui.perf.left_out")};
    float worst = 0;
    for (int k = 0; k < 2; k++) {
        float room = p->gw / 2 - (k ? 0 : 8 * p->s);
        float need = text_width(l, name[k], LABEL * p->s) + text_width(l, v[k], SMALL * p->s) + 8 * p->s;
        worst = need / room > worst ? need / room : worst;
    }
    g_counts_apart = worst > 1.0f || (g_counts_apart && worst > 0.85f);
    return g_counts_apart;
}

static void dev_rows(UiList *l, Plan *p, const UiPerfStats *s) {
    float room = p->gw / 2 - 8 * p->s;
    int pending = -1;
    p->ndev = 0;
    for (int k = 0; k < DEV_ALONE; k++) p->dev[p->ndev][0] = DEV_TOP[k], p->dev[p->ndev++][1] = -1;
    for (int k = 0; k < UI_PERF_DEV_LINES - DEV_ALONE; k++) {
        int g = DEV_GRID[k];
        float need = text_width(l, DEV_NAME(g), LABEL * p->s) + text_width(l, s->dev[g], SMALL * p->s) + 8 * p->s;
        g_wide[g] = need > room || (g_wide[g] && need > room * 0.85f);
        if (g_wide[g]) p->dev[p->ndev][0] = g, p->dev[p->ndev++][1] = -1;
        else if (pending < 0) pending = g;
        else p->dev[p->ndev][0] = pending, p->dev[p->ndev++][1] = g, pending = -1;
    }
    if (pending >= 0) p->dev[p->ndev][0] = pending, p->dev[p->ndev++][1] = -2;
}

// The number: the pictures shown a second, frame generation's among them; the game's own rate is then the line under it.
static int shown_rate(const UiPerfStats *s) { return s->framegen > 1 ? s->rate * (int)s->framegen : s->rate; }
static int base_line(char *out, size_t cap, const UiPerfStats *s) {
    if (s->framegen <= 1) return 0;
    char rate[16], n[16];
    snprintf(rate, sizeof rate, "%d", s->rate), snprintf(n, sizeof n, "%u", s->framegen);
    ui_strf(out, cap, "ui.perf.base", "rate", rate, "n", n, NULL);
    return 1;
}

// In a match with another PC: the ping, and how many of the last 64 steps waited for the other's buttons.
// doc: docs/dev/reference/perf-monitor.md#in-a-room
#define STEPS_KEPT 64
static int room_line(char *out, size_t cap, const UiPerfStats *s) {
    if (!s->room) return 0;
    char ping[24] = "-", waits[24];
    if (s->ping_ms >= 0) snprintf(ping, sizeof ping, "%d ms", s->ping_ms);
    snprintf(waits, sizeof waits, "%d/%d", s->stalled, STEPS_KEPT);
    ui_strf(out, cap, "ui.perf.room", "ping", ping, "waits", waits, NULL);
    return 1;
}

static Plan plan(UiList *l, const UiPerfStats *s, UiPerfMode mode, UiPerfCorner corner, int over_menu) {
    Plan p = {0};
    UiRect sc = ui_screen(l);   // the whole window, past the 16:9 area on a wider or taller one
    p.s = ui_perf_point(l), p.px = 1.0f / l->scale, p.o = p.s > p.px ? p.s : p.px, p.lh = LH * p.s;
    p.level = over_menu && mode > UI_PERF_FRAMETIME ? UI_PERF_FRAMETIME : mode;
    p.left = !over_menu && UI_PERF_LEFT(corner);
    p.gw = (p.level >= UI_PERF_BREAKDOWN ? GRAPH_W_WIDE : GRAPH_W) * p.s;
    char base[64];
    int has_base = base_line(base, sizeof base, s);
    char room_text[96];
    int has_room = room_line(room_text, sizeof room_text, s);
    float head = (32 + (has_base ? ROW : 0) + (has_room ? ROW : 0) + (p.level >= UI_PERF_FRAMETIME && s->have_ms ? ROW : 0)) * p.s;
    float body = p.level >= UI_PERF_GRAPH ? 62 * p.s : 0;
    if (p.level >= UI_PERF_BREAKDOWN) {
        p.counts_apart = counts_apart(l, &p, s);
        body += 10 * p.s + (FRAME_ROWS + GPU_ROWS + (s->neural_ms >= 0) + 1 + p.counts_apart) * p.lh + 12 * p.s;
    }
    if (p.level >= UI_PERF_DEV) {
        dev_rows(l, &p, s);
        body += 6 * p.s + (float)p.ndev * p.lh;
        const char *foot[FOOTER_MAX] = {s->version, s->cpu, s->gpu, s->driver, s->render[0], s->render[1],
                                        s->display[0], s->display[1]};
        for (int i = 0; i < FOOTER_MAX; i++) {
            if (i >= 4 && !foot[i][0]) continue;   // no picture yet: no render lines
            p.foot[p.nfoot++] = foot[i] && foot[i][0] ? foot[i] : "-";
        }
        body += 6 * p.s + (float)p.nfoot * p.lh;
    }
    // What a window has no room for goes: the render thread's lane and rows first, then the footer's last lines, then
    // the Dev lines' last rows.
    const float lane = (LANE + LANE_GAP) * p.s + REPLAY_ROWS * p.lh, room = sc.h - 2 * ui_perf_margin(l) - head;
    p.lane = p.level >= UI_PERF_BREAKDOWN && s->have_parts && body + lane <= room;
    if (p.lane) body += lane;
    while (p.nfoot > 1 && body > room) p.nfoot--, body -= p.lh;
    while (p.ndev > 1 && body > room) p.ndev--, body -= p.lh;
    float graph = p.level >= UI_PERF_GRAPH ? (8 + GH + (p.lane ? LANE_GAP + LANE : 4)) * p.s : 0;
    body -= graph;   // (the graph's own part has that much)
    p.head = whole(&p, head), p.graph = whole(&p, graph), p.body = body > 0.5f * p.px ? whole(&p, body) : 0;
    // the width as Longshot estimates its texts (0.56 of their size a character), in steps of 16 points
    char n[16];
    snprintf(n, sizeof n, "%d", shown_rate(s));
    float digits = strlen(n) > 3 ? (float)strlen(n) : 3.0f;
    float raw = digits * 0.56f * BIG * p.s * 1.15f + 4 * p.s + 3 * 0.56f * SMALL * p.s * 1.4f + 4 * p.s;
    if (has_base) raw = fmaxf(raw, text_width(l, base, SMALL * p.s));
    if (has_room) raw = fmaxf(raw, text_width(l, room_text, SMALL * p.s));
    if (p.level >= UI_PERF_GRAPH && p.gw + 36 * p.s > raw) raw = p.gw + 36 * p.s;
    if (p.level >= UI_PERF_FRAMETIME && 150 * p.s > raw) raw = 150 * p.s;
    // Longshot's 150 points fit its own font's frame-time line; ours draws Latin 10 % larger since the letters took the
    // console's heights (fonts.md#how-it-works), so that line is measured with our font at its widest ("99.9 ms",
    // "1% low 999 ms": ms_text's longest), and the column is never narrower than it (the text stayed out of it, 12-10)
    if (p.level >= UI_PERF_FRAMETIME) {
        char low[48];
        ui_strf(low, sizeof low, "ui.perf.low", "time", "00.0 ms", NULL);
        float line = text_width(l, "00.0 ms", SMALL * p.s) + 10 * p.s + text_width(l, low, SMALL * p.s);
        raw = line > raw ? line : raw;
    }
    for (int i = 0; i < p.nfoot; i++) {
        float w = (float)strlen(p.foot[i]) * 0.56f * LABEL * p.s;
        w = w < p.gw ? w : p.gw;
        raw = w > raw ? w : raw;
    }
    p.w = ceilf(raw / (16 * p.s)) * 16 * p.s;
    float m = ui_perf_margin(l);
    p.x = p.left ? sc.x + m : sc.x + sc.w - m - p.w, p.r = p.x + p.w;
    if (over_menu) p.top = sc.y + ui_frame_banner(l) + 10 * p.s;   // 10 points under the menu's banner
    else if (UI_PERF_BOTTOM(corner)) p.top = sc.y + sc.h - m - (p.head + p.graph + p.body);
    else p.top = sc.y + m;
    return p;
}

// ---- the parts
static void head(UiList *l, const Plan *p, const UiPerfStats *s) {
    float big = BIG * p->s, small = SMALL * p->s, gap = 4 * p->s;
    uint32_t c = p->level >= UI_PERF_FRAMETIME && s->fps > 0 ? GRADE[ui_perf_grade(s->fps, s->target_ms)]
                                                              : UI_C_PERF_GREEN;
    char n[16];
    snprintf(n, sizeof n, "%d", shown_rate(s));
    const char *fps = ui_str("ui.perf.fps");
    float nw = (float)strlen(n) * digit_cell(l, big), fw = text_width(l, fps, small);
    float nx = p->left ? p->x : p->r - fw - gap - nw;
    say(l, p->o, nx, p->top, n, big, c, RING_OUTLINE, START);
    say(l, p->o, nx + nw + gap, p->top + 14 * p->s, fps, small, c, RING_OUTLINE, START);
    float y = p->top + 32 * p->s;
    char base[64];
    if (base_line(base, sizeof base, s)) {
        say(l, p->o, p->left ? p->x : p->r, y, base, small, UI_C_PERF_SOFT, SOFT_OUTLINE, p->left ? START : END);
        y += ROW * p->s;
    }
    char room_text[96];
    if (room_line(room_text, sizeof room_text, s)) {
        say(l, p->o, p->left ? p->x : p->r, y, room_text, small, s->stalled ? GRADE[1] : UI_C_PERF_SOFT, SOFT_OUTLINE,
            p->left ? START : END);
        y += ROW * p->s;
    }
    if (p->level < UI_PERF_FRAMETIME || !s->have_ms) return;
    char ms[32], low[48], t[32] = "-";
    ms_text(ms, sizeof ms, s->frame_ms);
    if (s->low_ms > 0) ms_text(t, sizeof t, s->low_ms);
    ui_strf(low, sizeof low, "ui.perf.low", "time", t, NULL);
    float mw = text_width(l, ms, small), lw = text_width(l, low, small);
    float x = p->left ? p->x : p->r - mw - 10 * p->s - lw;
    uint32_t mc = s->frame_ms > 0 ? GRADE[ui_perf_grade(1000.0f / s->frame_ms, s->target_ms)] : UI_C_PERF_GREEN;
    say(l, p->o, x, y, ms, small, mc, SOFT_OUTLINE, START);
    say(l, p->o, x + mw + 10 * p->s, y, low, small, UI_C_PERF_SOFT, SOFT_OUTLINE, START);
}

// A line across [x0, x1] centred on y, w thick.
static void hline(UiList *l, float x0, float x1, float y, float w, uint32_t rgba) {
    ui_rect(l, (UiRect){x0, y - w * 0.5f, x1 - x0, w}, rgba);
}

// Each column's frame split into its parts, stacked from the floor y1 up in their colours, py units a millisecond, cut
// at the height `most`. doc: docs/dev/reference/perf-monitor.md#the-frames-parts
static void stacks(UiList *l, const UiPerfStats *s, float x1, float cw, float y1, float py, float most, int replay) {
    const PartLook *look = replay ? REPLAY : PART;
    for (int i = 0; i < s->ncols; i++) {
        const UiPerfCol *c = &s->cols[i];
        const uint32_t *us = replay ? c->parts.replay_us : c->parts.part_us;
        float x = x1 + cw * (3.0f - c->age), at = 0;
        for (int k = 0; k < (replay ? REPLAY_PARTS : FRAME_PARTS) && c->ms > 0 && at < most; k++) {
            float h = fminf((float)us[k] / 1000.0f * py, most - at);
            if (h <= 0) continue;
            ui_rect(l, (UiRect){x, y1 - at - h, cw, h}, (look[k].rgba & 0xffffffu) | 0xebu << 24);
            at += h;
        }
    }
}

// The last 4 s: a column a 62.5 ms slot (its slowest frame), sliding left as time passes, the two newest complete ones
// past the right edge; a line through the columns with a frame over an area fading to the floor (not at the
// Breakdown), a dark line under it; red dots over spikes (and, at the Breakdown, where pipelines were built or draws
// left out). Over them, the still part: the floor, the dashed line at the target's frame time, the scale's values.
static void graph(UiList *l, const Plan *p, const UiPerfStats *s, float g) {
    float x0 = p->left ? p->x : p->r - p->gw, x1 = x0 + p->gw, y0 = g + 8 * p->s, y1 = y0 + GH * p->s;
    float target = s->target_ms, top = s->top_ms > 0 ? s->top_ms : ui_perf_graph_top(target, 0);
    float cw = p->gw / UI_PERF_COLS, py = (y1 - y0) / top;
    float thin = 1.75f * p->s > p->px ? 1.75f * p->s : p->px, o = p->s > p->px ? p->s : p->px;
    float pts[2 * UI_PERF_KEEP], under[2 * UI_PERF_KEEP];
    int n = 0;
    ui_clip(l, (UiRect){x0, g, p->gw, p->graph});
    for (int i = 0; i < s->ncols; i++) {
        const UiPerfCol *c = &s->cols[i];
        if (c->ms <= 0) continue;   // no frame in its slot: the line joins across
        float x = x1 + cw * (3.0f - c->age) + cw * 0.5f, y = y1 - c->ms * py;
        y = y < y0 ? y0 : y;
        pts[2 * n] = under[2 * n] = x, pts[2 * n + 1] = y, under[2 * n + 1] = y + o, n++;
    }
    if (p->level >= UI_PERF_BREAKDOWN) stacks(l, s, x1, cw, y1, py, y1 - y0, 0);
    float ry1 = y1 + (LANE_GAP + LANE) * p->s;
    if (p->lane) stacks(l, s, x1, cw, ry1, LANE * p->s / top, LANE * p->s, 1);
    if (n >= 2) {
        if (p->level < UI_PERF_BREAKDOWN) ui_area(l, pts, n, y1, UI_C_PERF_AREA, UI_C_PERF_AREA & 0xffffffu);
        ui_polyline(l, under, n, (thin + o) / p->px, UI_C_PERF_LINE_UNDER);
        ui_polyline(l, pts, n, thin / p->px, UI_C_PERF_LINE);
    }
    for (int i = 0; i < s->ncols; i++) {
        const UiPerfCol *c = &s->cols[i];
        if (!c->spike && !(p->level >= UI_PERF_BREAKDOWN && c->ms > 0 && c->marked)) continue;
        float x = x1 + cw * (3.0f - c->age) + cw * 0.5f;
        ui_circle(l, x, y0 - 3 * p->s, 2.2f * p->s, UI_C_PERF_SPIKE_UNDER);
        ui_circle(l, x, y0 - 3 * p->s, 1.6f * p->s, UI_C_PERF_SPIKE);
    }
    ui_clip_none(l);
    hline(l, x0, x1, y1, o, UI_C_PERF_FLOOR);
    if (p->lane) hline(l, x0, x1, ry1, o, UI_C_PERF_FLOOR);
    char t[16];
    float lx = p->left ? x1 + 5 * p->s : x0 - 5 * p->s, rise = LABEL * p->s * 0.55f;
    float cap = y1 - target * py, w = 1.25f * p->s > p->px ? 1.25f * p->s : p->px;
    if (target > 0 && cap > y0) {
        hline(l, x0, x1, cap + w, w, UI_C_PERF_CAP_UNDER);
        for (float x = x0; x < x1; x += 7 * p->s) hline(l, x, x + 4 * p->s < x1 ? x + 4 * p->s : x1, cap, w, UI_C_PERF_CAP);
        snprintf(t, sizeof t, "%.1f", target);
        say(l, p->o, lx, cap - rise, t, LABEL * p->s, UI_C_PERF_CAP_LABEL, SOFT_OUTLINE, p->left ? START : END);
    }
    snprintf(t, sizeof t, top < 10 ? "%.1f" : "%.0f", top);
    say(l, p->o, lx, y0 - rise, t, LABEL * p->s, UI_C_PERF_TOP_LABEL, SOFT_OUTLINE, p->left ? START : END);
}

typedef struct {
    UiList *l;
    const Plan *p;
    float x0, x1, by;
} Body;

// A legend row's cell: column -1 the whole width, 0 the left half (8 points short of the middle), 1 the right half;
// a dot of the part's colour before the name, the value at the cell's right.
static void cell(Body *b, int column, uint32_t dot, int indent, const char *name, const char *value, uint32_t rgba) {
    const Plan *p = b->p;
    float half = p->gw / 2, c0 = column < 0 ? b->x0 : b->x0 + (float)column * half;
    float c1 = column < 0 ? b->x1 : c0 + half - (column ? 0 : 8 * p->s), nx = c0 + (indent ? 10 * p->s : 0);
    say(b->l, p->o, c1, b->by, value, SMALL * p->s, rgba, SOFT_OUTLINE, END);
    if (dot) {
        ui_round_rect(b->l, (UiRect){nx, b->by + p->lh / 2 - 3 * p->s, 6 * p->s, 6 * p->s}, 2 * p->s, dot);
        nx += 10 * p->s;
    }
    say(b->l, p->o, nx, b->by + p->s, name, LABEL * p->s, UI_C_PERF_SOFT, SOFT_OUTLINE, START);
}

// t cut to `width` at `size`, its end replaced by "..." when it is wider (a processor's 46-character name at the
// Dev footer passed the column's edge, 2026-12-10).
static void fit(UiList *l, const char *t, float size, float width, char *out, size_t cap) {
    snprintf(out, cap, "%s", t);
    size_t n = strlen(out);
    if (text_width(l, out, size) <= width) return;
    while (n > 0) {
        do n--;   // one character off, all of its UTF-8 bytes
        while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80);
        out[n] = 0;
        while (n > 0 && out[n - 1] == ' ') out[--n] = 0;
        char probe[132];
        snprintf(probe, sizeof probe, "%s...", out);
        if (text_width(l, probe, size) <= width || n == 0) {
            snprintf(out, cap, "%s", probe);
            return;
        }
    }
}

static void rule(Body *b) {
    const Plan *p = b->p;
    hline(b->l, b->x0, b->x1, b->by + 3 * p->s, p->o, UI_C_PERF_RULE);
    b->by += 6 * p->s;
}

// A frame's time in the legend, its share of the frame where `share`, in amber from 90 %: what holds the rate.
// doc: docs/dev/reference/perf-monitor.md#what-each-number-means
static void part(Body *b, const PartLook *look, float ms, float frame_ms, int share) {
    char v[64] = "-", t[32];
    float busy = frame_ms > 0 && ms > 0 ? 100 * ms / frame_ms : 0;
    if (ms >= 0) {
        ms_text(t, sizeof t, ms);
        if (share) snprintf(v, sizeof v, "%s  %.0f%%", t, busy < 100 ? busy : 100);
        else snprintf(v, sizeof v, "%s", t);
    }
    cell(b, -1, look->rgba, look->waits, ui_str(look->key), v, share && busy >= 90 ? GRADE[1] : UI_C_PERF_INK);
    b->by += b->p->lh;
}

// A heading; `beside`: what it names runs beside the frame above, not inside it.
static void heading(Body *b, const char *key, uint32_t rgba, int beside) {
    const Plan *p = b->p;
    say(b->l, p->o, b->x0, b->by + p->s, ui_str(key), LABEL * p->s, rgba, SOFT_OUTLINE, START);
    if (beside) say(b->l, p->o, b->x1, b->by, ui_str("ui.perf.parallel"), SMALL * p->s, UI_C_PERF_DIM, SOFT_OUTLINE, END);
    b->by += p->lh;
}

static void legend(Body *b, const PartLook *look, const float *ms, int n) {
    for (int i = 0; i < n; i++) {
        if (look[i].waits && !(i && look[i - 1].waits)) heading(b, "ui.perf.waiting_on", UI_C_PERF_SOFT, 0);
        part(b, &look[i], ms[i], 0, 0);
    }
}

static void body(UiList *l, const Plan *p, const UiPerfStats *s, float top) {
    Body b = {l, p, p->left ? p->x : p->r - p->gw, 0, top + 6 * p->s};
    b.x1 = b.x0 + p->gw;
    float label = LABEL * p->s;
    if (p->level >= UI_PERF_BREAKDOWN) {
        static const PartLook GPU = {"ui.perf.gpu_time", 0, 0}, DISPLAY = {"ui.perf.to_display", 0, 0},
                              NEURAL = {"ui.perf.neural", 0, 0};
        if (p->lane) b.by += 4 * p->s;
        legend(&b, PART, s->part_ms, FRAME_PARTS);
        if (p->lane) {
            heading(&b, "ui.perf.render_thread", UI_C_PERF_HEADING, 1);
            legend(&b, REPLAY, s->replay_ms, REPLAY_PARTS);
        }
        heading(&b, "ui.perf.gpu", UI_C_PERF_HEADING, 1);
        part(&b, &GPU, s->gpu_ms, s->frame_ms, 1);
        if (s->neural_ms >= 0) part(&b, &NEURAL, s->neural_ms, s->frame_ms, 1);
        part(&b, &DISPLAY, s->shown_ms, s->frame_ms, 0);
        rule(&b);
        char built[16], left[16];
        counts_text(s, built, left);
        cell(&b, p->counts_apart ? -1 : 0, 0, 0, ui_str("ui.perf.pipelines_built"), built,
             s->pipelines_built ? UI_C_PERF_RED : UI_C_PERF_DIM);
        if (p->counts_apart) b.by += p->lh;
        cell(&b, p->counts_apart ? -1 : 1, 0, 0, ui_str("ui.perf.left_out"), left,
             s->counts_known && s->left_out ? UI_C_PERF_RED : UI_C_PERF_DIM);
        b.by += p->lh;
    }
    if (p->level >= UI_PERF_DEV && p->ndev) {
        rule(&b);
        for (int r = 0; r < p->ndev; r++) {
            for (int k = 0; k < 2; k++) {
                int i = p->dev[r][k];
                if (k && i < 0) break;
                const char *val = s->dev[i][0] ? s->dev[i] : "-";
                int alarm = (i == 0 && s->vram_over) || (i == 5 && strcmp(val, "0 / 0") && strcmp(val, "-"));
                cell(&b, k ? 1 : p->dev[r][1] == -1 ? -1 : 0, 0, 0, DEV_NAME(i), val, alarm ? UI_C_PERF_RED : UI_C_PERF_INK);
            }
            b.by += p->lh;
        }
    }
    float fy = top + p->body - (float)p->nfoot * p->lh;
    for (int i = 0; i < p->nfoot; i++, fy += p->lh) {
        char line[128];
        fit(l, p->foot[i], label, p->w, line, sizeof line);
        say(l, p->o, p->left ? p->x : p->r, fy + p->s, line, label, UI_C_PERF_SOFT, SOFT_OUTLINE, p->left ? START : END);
    }
}

UiRect ui_perf_rect(UiList *l, const UiPerfStats *s, UiPerfMode mode, UiPerfCorner corner, int over_menu) {
    if (mode <= UI_PERF_OFF || mode >= UI_PERF_MODES || !s->shown) return (UiRect){0, 0, 0, 0};
    Plan p = plan(l, s, mode, corner, over_menu);
    return (UiRect){p.x, p.top, p.w, p.head + p.graph + p.body};
}

void ui_perf_draw(UiList *l, const UiPerfStats *s, UiPerfMode mode, UiPerfCorner corner, int over_menu) {
    if (mode <= UI_PERF_OFF || mode >= UI_PERF_MODES || !s->shown) return;
    Plan p = plan(l, s, mode, corner, over_menu);
    head(l, &p, s);
    if (p.level >= UI_PERF_GRAPH) graph(l, &p, s, p.top + p.head);
    if (p.body > 0) body(l, &p, s, p.top + p.head + p.graph);
}
