// The performance monitor's self-tests: its frame ring (alone and with a writer racing a reader), its model on a
// fake source with known answers, and its golden picture. doc: docs/dev/reference/perf-monitor.md#how-to-test-it
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "base/perf_frames.h"
#include "platform/platform.h"
#include "selftest.h"
#include "ui/ui_perf_model.h"
#include "ui/ui_perf_render.h"

#define MS 1000000ull

// ---- the ring
static void t_ring(Cpu *c) {
    (void)c;
    PerfFrame *f = malloc(sizeof *f * (PERF_FRAMES + 8));
    CHECK(f != NULL);
    if (!f) return;
    uint64_t rec = 0, hid = 0;
    perf_frames_reset();
    for (uint64_t i = 0; i < 3; i++) perf_frames_push(i, i, 0, 0, 0);   // hidden: nothing recorded, three counted
    perf_frames_counts(&rec, &hid);
    CHECK(rec == 0 && hid == 3);
    CHECK_EQ(perf_frames_copy(f, 16), 0);
    perf_frames_enable(1);
    for (uint64_t i = 1; i <= 10; i++) perf_frames_push(100 + i, i * 1000, 1000, 7, 9);
    CHECK_EQ(perf_frames_copy(f, 16), 10);
    CHECK(f[0].frame == 101 && f[9].frame == 110 && f[9].at_ns == 10000 && f[9].cpu_ns == 7 && f[9].proc_ns == 9);
    CHECK_EQ(perf_frames_copy(f, 4), 4);   // the newest four, oldest first
    CHECK(f[0].frame == 107 && f[3].frame == 110);
    for (uint64_t i = 11; i <= PERF_FRAMES + 110; i++) perf_frames_push(100 + i, i * 1000, 1000, 7, 9);   // around
    CHECK_EQ(perf_frames_copy(f, PERF_FRAMES + 8), PERF_FRAMES);
    CHECK(f[0].frame == 211 && f[PERF_FRAMES - 1].frame == PERF_FRAMES + 210);
    perf_frames_enable(0);   // hidden, then shown again: it starts empty
    perf_frames_push(1, 1, 1, 1, 1);
    perf_frames_enable(1);
    CHECK_EQ(perf_frames_copy(f, 16), 0);
    perf_frames_push(2, 2, 2, 2, 2);
    CHECK_EQ(perf_frames_copy(f, 16), 1);
    perf_frames_counts(&rec, &hid);
    CHECK(rec == PERF_FRAMES + 111 && hid == 4);
    perf_frames_reset();
    free(f);
}

// A writer pushing as fast as it can while a reader copies: every frame copied is whole (its five words written by
// one push) and the copy is a run of consecutive frames, however the two interleave.
static int g_stop_writer;
static void writer(void *arg) {
    (void)arg;
    for (uint64_t i = 1; !__atomic_load_n(&g_stop_writer, __ATOMIC_RELAXED); i++)
        perf_frames_push(i, i * 1000, i * 3, i * 5, i * 7);
}

static void t_ring_race(Cpu *c) {
    (void)c;
    PerfFrame *f = malloc(sizeof *f * PERF_FRAMES);
    CHECK(f != NULL);
    if (!f) return;
    perf_frames_reset();
    perf_frames_enable(1);
    __atomic_store_n(&g_stop_writer, 0, __ATOMIC_RELAXED);
    PlatThread *t = plat_thread_start(writer, NULL, 1 << 16, "selftest perf writer");
    CHECK(t != NULL);
    uint64_t copies = 0, frames = 0, torn = 0, gaps = 0;
    uint64_t end = plat_now_ns() + 300 * MS;
    while (t && plat_now_ns() < end) {
        int n = perf_frames_copy(f, PERF_FRAMES);
        for (int i = 0; i < n; i++) {
            uint64_t k = f[i].frame;
            torn += f[i].at_ns != k * 1000 || f[i].gap_ns != k * 3 || f[i].cpu_ns != k * 5 || f[i].proc_ns != k * 7;
            gaps += i && k != f[i - 1].frame + 1;
        }
        copies++, frames += (uint64_t)n;
    }
    __atomic_store_n(&g_stop_writer, 1, __ATOMIC_RELAXED);
    if (t) plat_thread_join(t);
    uint64_t rec = 0, hid = 0;
    perf_frames_counts(&rec, &hid);
    rt_log("selftest: perf-ring-race: %llu pushes, %llu copies of %llu frames: %llu torn, %llu out of order",
           (unsigned long long)rec, (unsigned long long)copies, (unsigned long long)frames, (unsigned long long)torn,
           (unsigned long long)gaps);
    CHECK(rec > PERF_FRAMES && copies > 10);   // the writer went around the ring while the reader copied
    CHECK_EQ(torn, 0);
    CHECK_EQ(gaps, 0);
    perf_frames_reset();
    free(f);
}

// ---- the model on a fake source: 1200 frames 20 ms apart (50 a second) but twelve at 40 ms and two at 100 ms
enum { NF = 1200 };
static PerfFrame g_ff[NF];
static uint64_t g_fnow, g_fpipes;
static int g_fcpu_zero = -1;   // a frame whose presenting thread's time is 0 (another thread presented), or -1

static int ff_frames(PerfFrame *out, int cap) {
    int n = NF < cap ? NF : cap;
    memcpy(out, g_ff + (NF - n), sizeof *out * (size_t)n);
    if (g_fcpu_zero >= NF - n) out[g_fcpu_zero - (NF - n)].cpu_ns = 0;
    return n;
}
static float ff_gpu(uint64_t frame) { return frame + 2 > g_ff[NF - 1].frame ? -1.0f : 9.0f; }
static uint64_t ff_pipes(void) { return g_fpipes; }
static int ff_vram(uint64_t *used, uint64_t *budget) {
    *used = 2ull << 30, *budget = 8ull << 30;
    return 1;
}
static int ff_ram(uint64_t *game, uint64_t *used, uint64_t *total) {
    (void)game, (void)used, (void)total;
    return 0;   // not told: the line says so
}
static int ff_threads(UiPerfThread *out, int cap) {
    static const struct { const char *name; double share; } T[] = {
        {"main", 0.50}, {"replay", 0.25}, {"", 0.10}, {"", 0.20}, {"audio", 0.05}};
    int n = 0;
    for (; n < 5 && n < cap; n++) {
        out[n].id = 10 + (uint32_t)n, out[n].cpu_ns = (uint64_t)(T[n].share * (double)g_fnow);
        snprintf(out[n].name, sizeof out[n].name, "%s", T[n].name);
    }
    return n;
}
static uint32_t ff_cpus(void) { return 8; }
static const UiPerfSource FAKE = {ff_frames, ff_gpu, ff_pipes, ff_vram, ff_ram, ff_threads, ff_cpus};

static int near(float a, float b) { return fabsf(a - b) < 0.01f; }

static void t_model(Cpu *c) {
    (void)c;
    uint64_t at = 1000 * MS;
    for (int i = 0; i < NF; i++) {
        uint64_t gap = i == 300 || i == 700 ? 100 * MS : i % 100 == 50 ? 40 * MS : 20 * MS;
        at += gap;
        g_ff[i] = (PerfFrame){5000 + (uint64_t)i, at, gap, 6 * MS, 30 * MS};
    }
    UiPerfModel m;
    CHECK(ui_perf_model_init(&m));
    uint64_t t = g_ff[NF - 1].at_ns + MS;   // 1 ms after the last present
    g_fnow = t, g_fpipes = 10;
    ui_perf_model_update(&m, &FAKE, UI_PERF_FULL, t);
    const UiPerfStats *s = &m.s;
    CHECK(s->have && s->frames == 25);   // the last half second: 25 frames of 20 ms
    CHECK(near(s->frame_ms, 20.0f) && near(s->fps, 50.0f));
    CHECK(near(s->low1_ms, 40.0f) && near(s->low01_ms, 100.0f));   // nearest rank of 1200: the 1188th and 1199th
    CHECK(near(s->gpu_ms, 9.0f) && near(s->thread_ms, 6.0f) && near(s->cores, 1.5f));
    CHECK(s->nbars > 190 && s->nbars <= 200 && s->top_ms == 25.0f);   // 95th percentile 20 x 1.2: the 25 ms step
    CHECK(s->bars[s->nbars - 1].x1 < 0.002f && near(s->bars[s->nbars - 1].ms, 20.0f));
    CHECK(s->bars[s->nbars - 1].gpu_ms < 0 && s->bars[0].gpu_ms == 9.0f);   // the newest two not completed yet
    CHECK(s->sampled && s->nthreads == 0 && s->cpus == 8);   // one thread sample: no shares yet
    CHECK(!s->ram_known && s->vram_known && s->vram_budget == 8ull << 30);
    CHECK(s->pipes_total == 10 && s->pipes_recent == 0 && s->nticks == 0);
    // half a second later: shares of that half second, and three pipelines made
    t += 500 * MS, g_fnow = t, g_fpipes = 13;
    ui_perf_model_update(&m, &FAKE, UI_PERF_FULL, t);
    CHECK_EQ(s->nthreads, 3);   // main 50 %, the unnamed two together 30 %, replay 25 %; audio 5 % left out
    CHECK(s->nthreads == 3 && !strcmp(s->threads[0].name, "main") && near(s->threads[0].pct, 50.0f));
    CHECK(s->nthreads == 3 && !s->threads[1].name[0] && near(s->threads[1].pct, 30.0f));
    CHECK(s->nthreads == 3 && !strcmp(s->threads[2].name, "replay") && near(s->threads[2].pct, 25.0f));
    CHECK(s->pipes_total == 13 && s->pipes_recent == 3 && s->nticks == 1 && s->ticks[0] == 0.0f);
    // no present for 500 ms by now: the frame being made counts, late (10 frames in the window, then 500 ms open)
    CHECK(s->frames == 0 && near(s->frame_ms, 501.0f) && s->fps < 2.0f);
    // a frame presented from another thread: no game-thread time (not a mean of some frames)
    ui_perf_model_reset(&m);
    t = g_ff[NF - 1].at_ns + MS, g_fnow = t, g_fcpu_zero = NF - 3;
    ui_perf_model_update(&m, &FAKE, UI_PERF_FRAMETIME, t);
    CHECK(s->thread_ms < 0 && s->nbars == 0 && !s->sampled);   // frametime: no graph, no machine lines
    // late: 300 ms after the last present, 10 frames in the window and the open one counted
    g_fcpu_zero = -1;
    ui_perf_model_update(&m, &FAKE, UI_PERF_FRAMETIME, t + 299 * MS);
    CHECK(s->frames == 10 && near(s->frame_ms, (200.0f + 300.0f) / 11.0f));
    ui_perf_model_free(&m);
    CHECK(ui_perf_mode_of("graph") == UI_PERF_GRAPH && ui_perf_mode_of("nonsense") == UI_PERF_OFF);
    CHECK(ui_perf_corner_of("bottom-left") == UI_PERF_BOTTOM_LEFT && ui_perf_corner_of(NULL) == UI_PERF_TOP_RIGHT);
}

// ---- the golden picture: the four modes in the four corners over a drawn court, on fixed numbers
static void t_golden(Cpu *c) {
    (void)c;
    char why[256];
    uint8_t *now = malloc((size_t)UI_PERF_GOLDEN_W * UI_PERF_GOLDEN_H * 3);
    CHECK(now != NULL);
    if (!now) return;
    st_golden_fonts();
    int drawn = ui_perf_render_golden(now, UI_PERF_GOLDEN_W, UI_PERF_GOLDEN_H, why, sizeof why);
    if (!drawn) rt_say("selftest: perf-golden: %s", why);
    CHECK(drawn);
    st_golden_check("perf-golden", drawn ? now : NULL, UI_PERF_GOLDEN_W, UI_PERF_GOLDEN_H,
                    "docs/images/perf-golden.png");
    free(now);
}

const SelfTest st_perf[] = {
    {"perf-ring", NULL, t_ring},
    {"perf-ring-race", NULL, t_ring_race},
    {"perf-model", NULL, t_model},
    {"perf-golden", NULL, t_golden},
    {NULL, NULL, NULL},
};
