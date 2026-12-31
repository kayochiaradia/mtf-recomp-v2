// The performance monitor drawn by the CPU on fixed numbers (see ui_perf_render.h).
// doc: docs/dev/reference/perf-monitor.md#how-to-test-it
#include "ui_perf_render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/png.h"
#include "ui_font.h"
#include "ui_image.h"
#include "ui_perf.h"
#include "ui_raster.h"
#include "ui_strings.h"

// ---- the fixed source: a minute of frames at the 60 Hz pace with a small jitter and some late frames, a GPU time,
// pipelines made at three moments, the back end's counters growing with the frames, fixed memory and CPU figures
#define S_NS 1000000000ull
#define NOW_NS (100 * S_NS)
static PerfFrame g_f[PERF_FRAMES];
static int g_nf;
static uint64_t g_now;   // the update in progress: the source answers as of then

static void make_frames(void) {
    if (g_nf) return;
    uint32_t r = 12345;
    uint64_t gaps[PERF_FRAMES];
    for (int i = 0; i < PERF_FRAMES; i++) {   // i: frames before the newest
        r = r * 1103515245u + 12345u;
        uint64_t gap = 16666667ull + (uint64_t)((r >> 16) % 1200) * 1000ull - 600000ull;
        if (i % 97 == 41) gap = 21000000ull;     // the lows: about one frame in a hundred a little late
        if (i % 499 == 250) gap = 34000000ull;   // and a missed slot now and then
        gaps[i] = gap;
    }
    gaps[54] = 24500000ull, gaps[126] = 33300000ull, gaps[204] = 58000000ull;   // late frames in the graph's 4 s
    uint64_t at = NOW_NS - 5000000ull;
    for (int i = 0; i < PERF_FRAMES; i++) {
        int k = PERF_FRAMES - 1 - i;   // oldest first
        g_f[k] = (PerfFrame){10000u + (uint64_t)k, at, gaps[i], 5200000ull + gaps[i] / 40, gaps[i] * 29 / 10, {{0}, {0}}};
        // the frame's parts: what a late frame has more of goes to the wait for the GPU, the rest of a usual one to pacing
        const uint64_t late = gaps[i] > 18000000ull ? gaps[i] - 16666667ull : 0, slot = late / 3;
        const uint64_t own[FRAME_PARTS] = {0, 900000, 3300000 + (uint64_t)(i % 7) * 120000, 700000, 1400000 + late, 5200000};
        const uint64_t none[FRAME_PARTS] = {0};
        frame_parts_split(gaps[i], own, none, 6100000 + slot, 400000 + slot, &g_f[k].parts);
        at -= gaps[i];
    }
    g_nf = PERF_FRAMES;
}

static int f_frames(PerfFrame *out, int cap) {
    int n = 0;
    while (n < g_nf && g_f[n].at_ns <= g_now) n++;   // the frames presented by then
    int first = n > cap ? n - cap : 0;
    memcpy(out, g_f + first, sizeof *out * (size_t)(n - first));
    return n - first;
}

static float f_gpu(uint64_t frame) {
    if (frame + 2 > g_f[g_nf - 1].frame) return -1.0f;   // the newest two: their GPU work not completed yet
    int t = (int)(frame % 60);
    return 8.5f + (float)(t < 30 ? t : 60 - t) * 0.05f;
}

static uint64_t f_pipes(void) {
    uint64_t n = 1800;
    n += g_now + 3400000000ull >= NOW_NS ? 2 : 0;
    n += g_now + 2100000000ull >= NOW_NS ? 3 : 0;
    n += g_now + 900000000ull >= NOW_NS ? 1 : 0;
    return n;
}

// The counters by the frames presented so far: a few thousand draws a frame, no draw skipped, textures loaded.
static int f_counters(GfxPerfCounters *c) {
    uint64_t k = 0;
    while (k < (uint64_t)g_nf && g_f[k].at_ns <= g_now) k++;
    *c = (GfxPerfCounters){3662 * k, 83 * k, 941 * k, 0, 73, 239495168ull, 1800000ull + 7000 * k, 0,
                           1920, 1080, 1920, 1080, 144, 1, 0, 1, "Display 1  144.00 Hz  VRR auto -> unknown  FIFO", 0, 0,
                           6100000ull * k, 300000ull * k, 21400000ull * k, k, 400000ull * k, 310000ull * k, -1};
    return 1;
}

static int f_vram(uint64_t *used, uint64_t *budget) {
    *used = 3887000000ull, *budget = 16000000000ull;
    return 1;
}

// The PC's figures: a process of 2.4 GiB, 21 of 64 GiB in use; its CPU time at 1.6 of 16 processors (10 %).
static int f_ram(uint64_t *process, uint64_t *used, uint64_t *total) {
    *process = 2576980378ull, *used = 22548578304ull, *total = 68719476736ull;
    return 1;
}
static uint64_t f_cpu_ns(void) { return g_now / 10 * 16; }
static uint32_t f_cpus(void) { return 16; }

static int f_pace(void) { return 60; }
static int f_room(int *ping_ms, int *stalled) { return *ping_ms = -1, *stalled = 0; }   // no match in a room

static const UiPerfSource FIXED = {f_frames, f_gpu, f_pipes, f_counters, f_vram, f_ram, f_cpu_ns, f_cpus, f_pace, f_room};

void ui_perf_fixed_stats(UiPerfStats *s, UiPerfMode mode) {
    memset(s, 0, sizeof *s);
    make_frames();
    UiPerfModel m;
    if (!ui_perf_model_init(&m)) return;
    static const double AT[] = {-3.8, -3.0, -2.0, -0.6, 0.0};   // seconds from now: the updates
    for (unsigned i = 0; i < sizeof AT / sizeof AT[0]; i++) {
        g_now = (uint64_t)((double)NOW_NS + AT[i] * 1e9);
        ui_perf_model_update(&m, &FIXED, mode, g_now);
    }
    *s = m.s;
    ui_perf_model_free(&m);
    s->version = "mtf-recomp v2, avx2 build, game 1.1.1";
    s->cpu = "The processor's name";
    s->gpu = "The GPU's name";
    s->driver = "The driver's name and version";
}

// ---- the court: sky, a wall, the court's blue in perspective, its white lines and the net
static void stroke(UiList *l, float ax, float ay, float bx, float by, float w, uint32_t rgba) {
    float dx = bx - ax, dy = by - ay, len = sqrtf(dx * dx + dy * dy);
    if (len <= 0) return;
    float nx = -dy / len * w * 0.5f, ny = dx / len * w * 0.5f;
    const float q[8] = {ax + nx, ay + ny, bx + nx, by + ny, bx - nx, by - ny, ax - nx, ay - ny};
    ui_convex(l, q, 4, rgba, 1.0f);
}

void ui_perf_court(UiList *l) {
    UiRect s = ui_screen(l);
    ui_rect_vgrad(l, (UiRect){s.x, s.y, s.w, s.h * 0.40f}, UI_RGBA(246, 250, 253, 255), UI_RGBA(176, 218, 242, 255));
    ui_rect(l, (UiRect){s.x, s.y + s.h * 0.40f, s.w, s.h * 0.05f}, UI_RGBA(46, 110, 84, 255));
    ui_rect_vgrad(l, (UiRect){s.x, s.y + s.h * 0.45f, s.w, s.h * 0.55f}, UI_RGBA(78, 156, 104, 255),
                  UI_RGBA(96, 178, 120, 255));
    float cx = s.x + s.w * 0.5f, y0 = s.y + s.h * 0.48f, y1 = s.y + s.h * 0.99f, a = s.w * 0.21f, b = s.w * 0.45f;
    const float court[8] = {cx - a, y0, cx + a, y0, cx + b, y1, cx - b, y1};
    ui_convex(l, court, 4, UI_RGBA(56, 128, 206, 255), 1.0f);
    const uint32_t white = UI_RGBA(250, 252, 255, 255);
    stroke(l, cx - a, y0, cx + a, y0, 3, white);
    stroke(l, cx - b, y1, cx + b, y1, 5, white);
    stroke(l, cx - a, y0, cx - b, y1, 4, white);
    stroke(l, cx + a, y0, cx + b, y1, 4, white);
    float t = 0.62f, ys = y0 + (y1 - y0) * t, ws = a + (b - a) * t;   // the near service line and the centre line
    stroke(l, cx - ws, ys, cx + ws, ys, 4, white);
    stroke(l, cx, y0 + (y1 - y0) * 0.22f, cx, ys, 4, white);
    float yn = y0 + (y1 - y0) * 0.22f, wn = a + (b - a) * 0.22f;
    ui_rect(l, (UiRect){cx - wn - 30, yn - 46, 2 * wn + 60, 46}, UI_RGBA(30, 34, 40, 150));   // the net
    ui_rect(l, (UiRect){cx - wn - 30, yn - 50, 2 * wn + 60, 6}, white);
}

// ---- the pictures
static int fonts(char *why, size_t cap, char *was, size_t was_cap) {
    if (!ui_fonts_open(why, cap)) return 0;
    snprintf(was, was_cap, "%s", ui_strings_code());
    ui_strings_language("en");   // the pictures and the golden scene are in English
    ui_fonts_prefer(UI_FACE_STANDARD);
    ui_perf_layout_forget();     // from a fresh layout, whatever was drawn before
    return 1;
}

// The list drawn into a w x h area of a picture whose rows are `stride` bytes apart (the area cleared first).
static void raster(UiList *l, uint8_t *rgb, uint32_t w, uint32_t h, uint64_t stride) {
    for (uint32_t y = 0; y < h; y++) memset(rgb + y * stride, 0, (size_t)w * 3);
    OvList v = ui_list_view(l);
    ui_raster(&v, rgb, w, h, stride);
}

// The golden scene: six screens in a 3 x 2 grid on the gutter's dark grey, each the court with one level at the top
// right, where the monitor sits by default (fps, frametime, graph / breakdown, dev), and the graph at the bottom left.
static void draw_golden(uint8_t *rgb, uint32_t w, uint32_t h) {
    static const UiPerfMode MODE[6] = {UI_PERF_FPS,       UI_PERF_FRAMETIME, UI_PERF_GRAPH,
                                       UI_PERF_BREAKDOWN, UI_PERF_DEV,       UI_PERF_GRAPH};
    static UiPerfStats s;   // large: not on the stack
    const uint32_t gut = UI_PERF_GOLDEN_GUTTER, tw = (w - 2 * gut) / 3, th = (h - gut) / 2;
    memset(rgb, 0x1c, (size_t)w * h * 3);
    UiList l = {0};
    for (int i = 0; i < 6; i++) {
        ui_list_begin(&l, tw, th, 1.0f);
        ui_list_textures(&l, ui_atlas(), ui_image_sheet());
        ui_perf_court(&l);
        ui_perf_fixed_stats(&s, MODE[i]);
        ui_perf_draw(&l, &s, MODE[i], i == 5 ? UI_PERF_BOTTOM_LEFT : UI_PERF_TOP_RIGHT, 0);
        uint32_t x = (uint32_t)(i % 3) * (tw + gut), y = (uint32_t)(i / 3) * (th + gut);
        raster(&l, rgb + ((size_t)y * w + x) * 3, tw, th, (uint64_t)w * 3);
    }
    ui_list_free(&l);
}

int ui_perf_render_golden(uint8_t *rgb, uint32_t w, uint32_t h, char *why, size_t cap) {
    char was[16];
    if (!fonts(why, cap, was, sizeof was)) return 0;
    draw_golden(rgb, w, h);
    ui_strings_language(was), ui_fonts_prefer(ui_strings_face());
    return 1;
}

int ui_perf_render_pages(const char *dir, char *why, size_t cap) {
    const uint32_t w = 1920, h = 1080;
    uint8_t *rgb = malloc((size_t)w * h * 3);
    static UiPerfStats s;
    char path[1200], was[16];
    int n = 0;
    if (!rgb) return snprintf(why, cap, "out of memory"), -1;
    if (!fonts(why, cap, was, sizeof was)) return free(rgb), -1;
    draw_golden(rgb, UI_PERF_GOLDEN_W, UI_PERF_GOLDEN_H);   // the golden picture fits in the 1920 x 1080 buffer
    snprintf(path, sizeof path, "%s/perf-golden.png", dir);
    n += png_write_rgb(path, rgb, UI_PERF_GOLDEN_W, UI_PERF_GOLDEN_H, (uint64_t)UI_PERF_GOLDEN_W * 3) != 0;
    UiList l = {0};
    for (int m = UI_PERF_FPS; m < UI_PERF_MODES; m++) {
        ui_list_begin(&l, w, h, 1.0f);
        ui_list_textures(&l, ui_atlas(), ui_image_sheet());
        ui_perf_court(&l);
        ui_perf_fixed_stats(&s, (UiPerfMode)m);
        ui_perf_draw(&l, &s, (UiPerfMode)m, UI_PERF_TOP_RIGHT, 0);
        raster(&l, rgb, w, h, (uint64_t)w * 3);
        snprintf(path, sizeof path, "%s/perf-%s.png", dir, ui_perf_mode_name((UiPerfMode)m));
        n += png_write_rgb(path, rgb, w, h, (uint64_t)w * 3) != 0;
    }
    ui_list_free(&l);
    free(rgb);
    ui_strings_language(was), ui_fonts_prefer(ui_strings_face());
    return n;
}
