// The performance monitor's self-tests: its frame ring (alone and with a writer racing a reader), its model on a
// fake source with known answers (Longshot's rules), where its column sits, and its golden picture.
// doc: docs/dev/reference/perf-monitor.md#how-to-test-it
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg_table.h"
#include "base/log.h"
#include "base/perf_frames.h"
#include "platform/platform.h"
#include "selftest.h"
#include "ui/ui_font.h"
#include "ui/ui_perf.h"
#include "ui/ui_perf_model.h"
#include "ui/ui_perf_render.h"
#include "ui/ui_perf_source.h"
#include "ui/ui_strings.h"
#include "ui/ui_theme.h"

#define MS 1000000ull

// ---- the ring
static void t_ring(Cpu *c) {
    (void)c;
    PerfFrame *f = malloc(sizeof *f * (PERF_FRAMES + 8));
    CHECK(f != NULL);
    if (!f) return;
    uint64_t rec = 0, hid = 0;
    perf_frames_reset();
    for (uint64_t i = 0; i < 3; i++) perf_frames_push(i, i, 0, 0, 0, NULL);   // hidden: nothing recorded, three counted
    perf_frames_counts(&rec, &hid);
    CHECK(rec == 0 && hid == 3);
    CHECK_EQ(perf_frames_copy(f, 16), 0);
    perf_frames_enable(1);
    for (uint64_t i = 1; i <= 10; i++) perf_frames_push(100 + i, i * 1000, 1000, 7, 9, NULL);
    CHECK_EQ(perf_frames_copy(f, 16), 10);
    CHECK(f[0].frame == 101 && f[9].frame == 110 && f[9].at_ns == 10000 && f[9].cpu_ns == 7 && f[9].proc_ns == 9);
    CHECK_EQ(perf_frames_copy(f, 4), 4);   // the newest four, oldest first
    CHECK(f[0].frame == 107 && f[3].frame == 110);
    for (uint64_t i = 11; i <= PERF_FRAMES + 110; i++) perf_frames_push(100 + i, i * 1000, 1000, 7, 9, NULL);   // around
    CHECK_EQ(perf_frames_copy(f, PERF_FRAMES + 8), PERF_FRAMES);
    CHECK(f[0].frame == 211 && f[PERF_FRAMES - 1].frame == PERF_FRAMES + 210);
    perf_frames_enable(0);   // hidden, then shown again: it starts empty
    perf_frames_push(1, 1, 1, 1, 1, NULL);
    perf_frames_enable(1);
    CHECK_EQ(perf_frames_copy(f, 16), 0);
    perf_frames_push(2, 2, 2, 2, 2, NULL);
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
        {
        FrameParts p = {{(uint32_t)i, 1, 2, 3, 4, (uint32_t)i}, {5, 6, (uint32_t)i}};
        perf_frames_push(i, i * 1000, i * 3, i * 5, i * 7, &p);
    }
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
            torn += f[i].at_ns != k * 1000 || f[i].gap_ns != k * 3 || f[i].cpu_ns != k * 5 || f[i].proc_ns != k * 7 ||
                    f[i].parts.part_us[0] != (uint32_t)k || f[i].parts.part_us[5] != (uint32_t)k ||
                    f[i].parts.replay_us[2] != (uint32_t)k;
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

// ---- where a frame's time went: the split on known waits, then the counting on this thread
static uint32_t parts_sum(const FrameParts *p) {
    uint32_t n = 0;
    for (int i = 0; i < FRAME_PARTS; i++) n += p->part_us[i];
    return n;
}

static void other_waits(void *arg) {
    (void)arg;
    frame_parts_wait_shared(FRAME_WAIT_GPU, 1);   // a thread that never presents: shared, 1 ns
}

static void t_parts(Cpu *c) {
    (void)c;
    FrameParts p;
    const uint64_t own[FRAME_PARTS] = {0, 1 * MS, 6 * MS, 0, 2 * MS, 1 * MS}, none[FRAME_PARTS] = {0};
    const uint64_t shared[FRAME_PARTS] = {0, 0, 0, 2 * MS, 1 * MS, 9 * MS};
    frame_parts_split(16 * MS, own, none, 6 * MS, 1 * MS, &p);
    CHECK(p.part_us[FRAME_GAME] == 6000 && p.part_us[FRAME_WAIT_THREADS] == 6000 && parts_sum(&p) == 16000);
    CHECK(p.replay_us[REPLAY_WORK] == 5000 && p.replay_us[REPLAY_SLOT] == 1000 && p.replay_us[REPLAY_IDLE] == 10000);
    // what the other threads waited for names the wait for them: 2 ms, 1 ms, then the 3 left of the 9
    frame_parts_split(16 * MS, own, shared, 0, 0, &p);
    CHECK(p.part_us[FRAME_WAIT_RENDER] == 2000 && p.part_us[FRAME_WAIT_GPU] == 3000 && p.part_us[FRAME_PACING] == 4000);
    CHECK(p.part_us[FRAME_WAIT_THREADS] == 0 && p.part_us[FRAME_GAME] == 6000 && parts_sum(&p) == 16000);
    // waits begun before the frame: scaled to it, and nothing left for the game
    frame_parts_split(5 * MS, own, none, 20 * MS, 10 * MS, &p);
    CHECK(p.part_us[FRAME_GAME] == 0 && p.part_us[FRAME_WAIT_THREADS] == 3000 && parts_sum(&p) == 5000);
    CHECK(p.replay_us[REPLAY_WORK] == 2500 && p.replay_us[REPLAY_SLOT] == 2500 && p.replay_us[REPLAY_IDLE] == 0);
    // off: no clock and nothing measured; on: from the second present
    frame_parts_enable(0);
    CHECK(frame_parts_clock() == 0 && frame_parts_enter() == 0 && !frame_parts_present(16 * MS, &p) && !parts_sum(&p));
    frame_parts_enable(1);
    CHECK(!frame_parts_present(16 * MS, &p));
    uint64_t in = frame_parts_enter();
    frame_parts_wait_shared(FRAME_WAIT_GPU, 0);
    uint64_t asleep = frame_parts_clock();   // 4 ms asleep, inside the renderer
    plat_sleep_until(asleep + 4 * MS);
    frame_parts_wait(FRAME_WAIT_THREADS, asleep);
    frame_parts_leave(in);
    frame_parts_replay(REPLAY_WORK, 3 * MS);
    PlatThread *t = plat_thread_start(other_waits, NULL, 1 << 16, "selftest perf waits");
    if (t) plat_thread_join(t);
    CHECK(frame_parts_present(16 * MS, &p) && parts_sum(&p) >= 15999 && parts_sum(&p) <= 16001);
    CHECK(p.part_us[FRAME_WAIT_THREADS] >= 4000 && p.part_us[FRAME_WAIT_THREADS] < 9000);
    CHECK(p.replay_us[REPLAY_WORK] == 3000 && p.replay_us[REPLAY_IDLE] == 13000);
    frame_parts_enable(0);
}

// ---- the model on a fake source: 1200 frames 20 ms apart (50 a second) but twelve at 40 ms and two at 100 ms; the
// source answers as of g_fnow (the frames presented by then, counters that grew with them)
enum { NF = 1200 };
static PerfFrame g_ff[NF];
static uint64_t g_fnow, g_fpipes;
static uint32_t g_fhz = 144;   // the PC display's refresh under the window

static int ff_count(void) {
    int n = 0;
    while (n < NF && g_ff[n].at_ns <= g_fnow) n++;
    return n;
}
static int ff_frames(PerfFrame *out, int cap) {
    int n = ff_count(), first = n > cap ? n - cap : 0;
    memcpy(out, g_ff + first, sizeof *out * (size_t)(n - first));
    return n - first;
}
static float ff_gpu(uint64_t frame) { return frame + 2 > g_ff[NF - 1].frame ? -1.0f : 9.0f; }
static uint64_t ff_pipes(void) { return g_fpipes; }
static int ff_smaa;
static int ff_counters(GfxPerfCounters *c) {
    uint64_t k = (uint64_t)ff_count();
    *c = (GfxPerfCounters){100 * k, 3 * k, 20 * k, k / 400, 50, 3ull << 30, k << 20, 0, 1920, 1080, 2560, 1440,
                           g_fhz, 1, k, !ff_smaa, "Display 2  164.55 Hz  VRR on -> on  FIFO", ff_smaa, 0,
                           g_fnow / 4, g_fnow / 50, k * 9 * MS, k,
                           k * MS / 4, k * MS / 2, 2.5f};
    return 1;
}
static int ff_vram(uint64_t *used, uint64_t *budget) {
    *used = 9ull << 30, *budget = 8ull << 30;   // over the budget: VRAM in red
    return 1;
}
static int ff_ram(uint64_t *process, uint64_t *used, uint64_t *total) {
    *process = 3ull << 29, *used = 21ull << 30, *total = 64ull << 30;   // 1.5 GiB; 21 of 64 GiB
    return 1;
}
static uint64_t ff_cpu_ns(void) { return g_fnow / 8 * 3; }   // 3/8 of a processor of 12: 3 %
static uint32_t ff_cpus(void) { return 12; }
static int g_fpace = 60;
static int ff_pace(void) { return g_fpace; }
static int g_froom;            // a match in a room: its ping 32 ms, 5 of the last 64 steps waited
static int ff_room(int *ping_ms, int *stalled) { return *ping_ms = 32, *stalled = 5, g_froom; }
static const UiPerfSource FAKE = {ff_frames, ff_gpu, ff_pipes, ff_counters, ff_vram, ff_ram, ff_cpu_ns, ff_cpus, ff_pace, ff_room};

static int near(float a, float b) { return fabsf(a - b) < 0.01f; }

static void t_model(Cpu *c) {
    (void)c;
    char was[16];   // the Dev and render lines are the menu's texts (ui.perf.*): English here, Portuguese below
    snprintf(was, sizeof was, "%s", ui_strings_code());
    ui_strings_language("en");
    uint64_t at = 1000 * MS;
    for (int i = 0; i < NF; i++) {
        uint64_t gap = i == 300 || i == 700 ? 100 * MS : i % 100 == 50 ? 40 * MS : 20 * MS;
        at += gap;
        g_ff[i] = (PerfFrame){5000 + (uint64_t)i, at, gap, 6 * MS, 30 * MS, {{(uint32_t)(gap / 1000) - 9000, 1000, 2000, 3000, 1500, 1500}, {5000, 500, 14500}}};
    }
    UiPerfModel m;
    CHECK(ui_perf_model_init(&m));
    const UiPerfStats *s = &m.s;
    // A: 600 ms before the last present. The first reading starts the rate's first half second: nothing shown yet
    uint64_t t = g_ff[NF - 1].at_ns - 600 * MS;
    g_fnow = t, g_fpipes = 10;
    ui_perf_model_update(&m, &FAKE, UI_PERF_DEV, t);
    CHECK(!s->shown && s->rate == 0);
    CHECK(s->have_ms && near(s->frame_ms, 20.8333f));   // 24 frames in the half second, one of them 40 ms
    CHECK(near(s->low_ms, 52.0f));   // 491 frames in 10 s: the slowest 5 (one of 100 ms, four of 40) a mean of 52
    CHECK(!strcmp(s->dev[2], "-") && !strcmp(s->dev[6], "-"));   // Dev's first reading: no stretch yet
    CHECK(!strcmp(s->dev[0], "9.0 of 8.0 GB") && s->vram_over && !strcmp(s->dev[1], "50, 3.0 GB"));
    CHECK(!strcmp(s->dev[7], "10"));
    CHECK(s->shown_ms < 0 && !strcmp(s->dev[UI_PERF_DEV_SLOTS], "-") && !strcmp(s->dev[UI_PERF_DEV_SUBMITS], "-"));
    CHECK(!strcmp(s->dev[UI_PERF_DEV_RAM], "1.5 GB, PC 21.0 of 64.0 GB") && !strcmp(s->dev[UI_PERF_DEV_CPU], "-"));
    CHECK(near(s->target_ms, UI_PERF_TARGET_MS));   // a 144 Hz display: the game's own 60
    CHECK(!strcmp(s->display[0], "Display 2  164.55 Hz") && !strcmp(s->display[1], "VRR on -> on  FIFO"));
    CHECK(!strcmp(s->render[0], "Resolution 1920x1080 to 2560x1440 (75%)"));
    CHECK(!strcmp(s->render[1], "Upscaling: off (stretched), AA: FXAA"));
    // B: half a second later, 25 frames came: 50 a second; three pipelines were built
    t += 500 * MS, g_fnow = t, g_fpipes = 13;
    ui_perf_model_update(&m, &FAKE, UI_PERF_DEV, t);
    CHECK(s->shown && s->rate == 50 && near(s->fps, 50.0f));
    CHECK(s->have_ms && near(s->frame_ms, 20.0f) && near(s->low_ms, 52.0f));
    CHECK(near(s->gpu_ms, 9.0f) && s->pipelines_built == 3 && s->counts_known && s->left_out == 0);
    CHECK(near(s->thread_ms, 6.0f) && near(s->cores, 1.5f));   // the log's: 6 ms of the thread, 30 of the process
    CHECK(!strcmp(s->dev[2], "100") && !strcmp(s->dev[3], "3") && !strcmp(s->dev[4], "20"));
    CHECK(!strcmp(s->dev[6], "50.0 MB/s") && !strcmp(s->dev[UI_PERF_DEV_WRITES], "0.0 MB"));   // 25 frames' MiB in half a second
    CHECK(!strcmp(s->dev[5], "0 / 1"));
    // the parts a frame: a usual one of 20 ms, 9 of them not the game's own; each picture shown 9 ms after
    CHECK(s->have_parts && near(s->part_ms[FRAME_GAME], 11.0f) && near(s->part_ms[FRAME_WAIT_RENDER], 3.0f));
    CHECK(near(s->part_ms[FRAME_PACING], 1.5f) && near(s->replay_ms[REPLAY_WORK], 5.0f) && near(s->shown_ms, 9.0f));
    CHECK(near(s->neural_ms, 2.5f) && near(s->replay_ms[REPLAY_SLOT], 0.5f) && near(s->replay_ms[REPLAY_IDLE], 14.5f));
    CHECK(!strcmp(s->dev[UI_PERF_DEV_SLOTS], "0.25 ms") && !strcmp(s->dev[UI_PERF_DEV_SUBMITS], "0.50 ms"));
    CHECK(!strcmp(s->dev[UI_PERF_DEV_CPU], "3% of 12 logical CPUs"));   // 3/8 of a processor's time of 12
    // the graph: 67 complete columns, the newest 1.8 slots old, each a slot's slowest frame; two of 40 ms, spikes
    CHECK_EQ(s->ncols, UI_PERF_KEEP - 1);
    CHECK(near(s->cols[s->ncols - 1].age, 1.8f) && near(s->cols[s->ncols - 1].ms, 20.0f));
    CHECK(near(s->top_ms, 2 * UI_PERF_TARGET_MS));   // the usual column 20 ms: twice the target
    int spikes = 0, forties = 0, marked = 0;
    for (int i = 0; i < s->ncols; i++) {
        spikes += s->cols[i].spike, forties += near(s->cols[i].ms, 40.0f), marked += s->cols[i].marked;
        if (s->cols[i].spike) CHECK(near(s->cols[i].ms, 40.0f) && s->cols[i].parts.part_us[FRAME_GAME] == 31000);
    }
    CHECK(spikes == 2 && forties == 2 && marked == 0);   // the pipelines grew since A: the filling column, not shown yet
    // C: the last present was 400 ms ago, 100 ms after B's reading: no present half a second past it, so no reading
    // (Longshot reads at a present); the texts go on: 5 frames in the half second
    t += 500 * MS, g_fnow = t;
    ui_perf_model_update(&m, &FAKE, UI_PERF_DEV, t);
    CHECK(s->rate == 50 && s->have_ms && near(s->frame_ms, 20.0f) && near(s->low_ms, 40.0f));
    CHECK(near(s->top_ms, 2 * UI_PERF_TARGET_MS));
    marked = 0;
    for (int i = 0; i < s->ncols; i++) marked += s->cols[i].marked;
    CHECK_EQ(marked, 1);   // B's column complete now: its dot (pipelines built while it filled) at the Breakdown
    // D: a second past B's reading with no present after the half: read at the moment, 5 frames in 1.5 s
    t += 1000 * MS, g_fnow = t;
    ui_perf_model_update(&m, &FAKE, UI_PERF_FRAMETIME, t);
    CHECK(s->shown && s->rate == 3 && !s->have_ms);
    // E: a second more with none: the rate 0, nothing shown (as Longshot's)
    t += 1000 * MS, g_fnow = t;
    ui_perf_model_update(&m, &FAKE, UI_PERF_FRAMETIME, t);
    CHECK(!s->shown && s->rate == 0 && !s->have_ms);
    g_fhz = 50;   // a 50 Hz display with V-Sync: its period is the target (Longshot's rule)
    ui_perf_model_update(&m, &FAKE, UI_PERF_FRAMETIME, t);
    CHECK(near(s->target_ms, 20.0f));
    g_fhz = 165, g_fpace = 165;   // a match at a cap of 165: that rate is the target, not the console's 60
    ui_perf_model_update(&m, &FAKE, UI_PERF_FRAMETIME, t);
    CHECK(near(s->target_ms, 1000.0f / 165));
    g_fhz = 144;                  // a slower display with V-Sync: the display's
    ui_perf_model_update(&m, &FAKE, UI_PERF_FRAMETIME, t);
    CHECK(near(s->target_ms, 1000.0f / 144));
    g_fpace = 30;                 // a cap of 30 kept is on pace
    ui_perf_model_update(&m, &FAKE, UI_PERF_FRAMETIME, t);
    CHECK(near(s->target_ms, 1000.0f / 30));
    g_fpace = 60;
    CHECK(!s->room);
    g_froom = 1, t += 250 * MS, g_fnow = t;   // a match in a room began: read with the texts
    ui_perf_model_update(&m, &FAKE, UI_PERF_FPS, t);
    CHECK(s->room && s->ping_ms == 32 && s->stalled == 5);
    g_froom = 0, t += 250 * MS, g_fnow = t;
    ui_perf_model_update(&m, &FAKE, UI_PERF_FPS, t);
    CHECK(!s->room);
    ui_perf_model_free(&m);
    ff_smaa = 3;
    // the same readings as A and B on a new model, in the menu's other language
    ui_strings_language("pt-BR");
    CHECK(ui_perf_model_init(&m));
    t = g_ff[NF - 1].at_ns - 600 * MS, g_fnow = t;
    ui_perf_model_update(&m, &FAKE, UI_PERF_DEV, t);
    CHECK(!strcmp(s->dev[0], "9.0 de 8.0 GB") && !strcmp(s->dev[UI_PERF_DEV_RAM], "1.5 GB, PC 21.0 de 64.0 GB"));
    CHECK(!strcmp(s->render[0], "Resolução 1920x1080 para 2560x1440 (75%)"));
    CHECK(!strcmp(s->render[1], "Upscaling: desligado (esticado), AA: SMAA Alto"));
    ff_smaa = 0;
    t += 500 * MS, g_fnow = t;
    ui_perf_model_update(&m, &FAKE, UI_PERF_DEV, t);
    CHECK(!strcmp(s->dev[UI_PERF_DEV_CPU], "3% de 12 CPUs lógicas"));
    ui_perf_model_free(&m);
    ui_strings_language(was);
    // Longshot's rules
    CHECK(ui_perf_steady(50, 50.6f) == 50 && ui_perf_steady(50, 50.8f) == 51 && ui_perf_steady(50, 49.3f) == 50);
    CHECK(ui_perf_steady(0, 49.5f) == 50 && ui_perf_steady(50, 0) == 0 && ui_perf_steady(50, 44.2f) == 44);
    CHECK(ui_perf_grade(57.1f, UI_PERF_TARGET_MS) == 0 && ui_perf_grade(56.9f, UI_PERF_TARGET_MS) == 1);
    CHECK(ui_perf_grade(40.1f, UI_PERF_TARGET_MS) == 1 && ui_perf_grade(39.9f, UI_PERF_TARGET_MS) == 2);
    CHECK(ui_perf_grade(57.1f, 0) == 0);   // no target: graded against the game's own 60
    CHECK(near(ui_perf_graph_top(UI_PERF_TARGET_MS, 31.0f), 4 * UI_PERF_TARGET_MS));   // 31 x 1.1 past twice
    CHECK(near(ui_perf_graph_top(UI_PERF_TARGET_MS, 200.0f), 4 * UI_PERF_TARGET_MS));  // four times at most
    CHECK(near(ui_perf_graph_top(0, 5.0f), 8.0f) && near(ui_perf_graph_top(0, 0), 4.0f));
    char name[64];
    ui_perf_hardware_name(name, sizeof name, "Intel(R) Core(TM) i9-11900K CPU @ 3.50GHz", 1);
    CHECK(!strcmp(name, "Intel Core i9-11900K"));
    ui_perf_hardware_name(name, sizeof name, "AMD Ryzen 5 5600X 6-Core Processor", 1);
    CHECK(!strcmp(name, "AMD Ryzen 5 5600X"));
    ui_perf_hardware_name(name, sizeof name, "AMD Radeon RX 6750 XT (RADV NAVI22)", 0);
    CHECK(!strcmp(name, "AMD Radeon RX 6750 XT"));
    ui_perf_hardware_name(name, sizeof name, "NVIDIA GeForce RTX 5080", 0);
    CHECK(!strcmp(name, "NVIDIA GeForce RTX 5080"));
    CHECK(ui_perf_mode_of("breakdown") == UI_PERF_BREAKDOWN && ui_perf_mode_of("full") == UI_PERF_OFF);
    CHECK(ui_perf_corner_of("bottom-left") == UI_PERF_BOTTOM_LEFT && ui_perf_corner_of(NULL) == UI_PERF_TOP_RIGHT);
    CHECK(UI_PERF_LEFT(UI_PERF_TOP_LEFT) && UI_PERF_BOTTOM(UI_PERF_BOTTOM_RIGHT) && !UI_PERF_LEFT(UI_PERF_TOP_RIGHT));
}

// ---- where it sits: Longshot's corner (top right by default), margin and size, following the window and menu size
static float px_right(const UiList *l, UiRect r) { return ui_to_px_x(l, r.x + r.w); }
static float px_bottom(const UiList *l, UiRect r) { return ui_to_px_y(l, r.y + r.h); }

// Every pixel the list's commands can draw (each triangle's box cut by its command's clip) lies in the pixel box
// [x0, x1] x [y0, y1], give or take `slack`: nothing of the monitor outside its column.
static int drawn_inside(const UiList *l, float x0, float y0, float x1, float y1, float slack) {
    for (uint32_t c = 0; c < l->ncmd; c++) {
        const OvCmd *k = &l->cmd[c];
        for (uint32_t i = k->first; i < k->first + k->count; i++) {
            const OvVertex *v = &l->v[l->idx[i]];
            float x = v->x < (float)k->clip[0] ? (float)k->clip[0] : v->x > (float)k->clip[2] ? (float)k->clip[2] : v->x;
            float y = v->y < (float)k->clip[1] ? (float)k->clip[1] : v->y > (float)k->clip[3] ? (float)k->clip[3] : v->y;
            if (x < x0 - slack || x > x1 + slack || y < y0 - slack || y > y1 + slack) return 0;
        }
    }
    return 1;
}

// No two texts the monitor draws cover each other (their em boxes cross by more than a pixel across and a third of the
// smaller one's height down), in every language, menu size and window, with the docs' numbers and with the widest
// values a PC gives (the owner saw texts over each other at Dev in pt-BR at 2560x1440, 2026-12-10).
// doc: docs/dev/reference/perf-monitor.md#how-it-looks
static int texts_apart(const UiList *l, const UiPerfText *t, int n, const char *what) {
    float px = 1.0f / l->scale;
    for (int i = 0; i < n; i++)
        for (int k = i + 1; k < n; k++) {
            const UiPerfText *a = &t[i], *b = &t[k];
            float ox = fminf(a->x + a->w, b->x + b->w) - fmaxf(a->x, b->x);
            float oy = fminf(a->y + a->h, b->y + b->h) - fmaxf(a->y, b->y);
            if (ox > px && oy > fminf(a->h, b->h) / 3) {
                rt_say("selftest: perf-place: %s: \"%s\" covers \"%s\" (%.1f px across)", what, a->text, b->text,
                       ox * l->scale);
                return 0;
            }
        }
    return 1;
}

// The widest values a PC gives each line (perf-monitor.md#what-it-shows), in the menu's language: five-digit counters,
// a 46-character processor name, a slow frame.
static void widest_stats(UiPerfStats *s) {
    static const char *const DEV[UI_PERF_DEV_LINES] = {"", "12345, 12.3 GB", "123456", "12345", "12345",
                                                        "12345 / 12345", "1234.5 MB/s", "123456",
                                                        "1234.5 MB", "", "", "123.45 ms", "123.45 ms"};
    s->rate = 144, s->frame_ms = 99.9f, s->low_ms = 999.0f, s->gpu_ms = 99.9f;
    s->shown_ms = s->neural_ms = 99.9f, s->framegen = 4;
    for (int i = 0; i < FRAME_PARTS; i++) s->part_ms[i] = 99.9f;
    for (int i = 0; i < REPLAY_PARTS; i++) s->replay_ms[i] = 99.9f;
    s->pipelines_built = 99999, s->left_out = 99999, s->counts_known = 1;
    for (int i = 0; i < UI_PERF_DEV_LINES; i++) snprintf(s->dev[i], sizeof s->dev[i], "%s", DEV[i]);
    ui_strf(s->dev[0], sizeof s->dev[0], "ui.perf.dev.vram.value", "used", "15.9", "budget", "15.9", NULL);
    ui_strf(s->dev[UI_PERF_DEV_RAM], sizeof s->dev[0], "ui.perf.dev.ram.value", "process", "12.4", "used", "63.9",
            "total", "64.0", NULL);
    ui_strf(s->dev[UI_PERF_DEV_CPU], sizeof s->dev[0], "ui.perf.dev.cpu.value", "share", "100", "n", "128", NULL);
    ui_strf(s->render[0], sizeof s->render[0], "ui.perf.render.scaled", "w", "3840", "h", "2160", "out_w", "7680",
            "out_h", "4320", "share", "50", NULL);
    ui_strf(s->render[1], sizeof s->render[1], "ui.perf.render.methods", "upscaling",
            ui_str("ui.perf.upscaling.stretched"), "aa", "SMAA Medium", NULL);
    s->cpu = "11th Gen Intel(R) Core(TM) i9-11900K @ 3.50GHz";
    s->gpu = "NVIDIA GeForce RTX 5080 Laptop GPU";
    s->driver = "NVIDIA 621.47, Vulkan 1.4.357";
}

static void t_place(Cpu *c) {
    (void)c;
    const char *def = NULL;
    for (int i = 0; i < CFG_TABLE.noptions; i++)
        if (!strcmp(CFG_TABLE.options[i].key, "perf-position")) def = CFG_TABLE.options[i].def;
    CHECK(def && !strcmp(def, "top-right") && ui_perf_corner_of(def) == UI_PERF_TOP_RIGHT);
    st_golden_fonts();
    char why[256], was[16];
    int fonts = ui_fonts_open(why, sizeof why);
    if (!fonts) rt_say("selftest: perf-place: %s", why);
    CHECK(fonts);
    if (!fonts) return;
    snprintf(was, sizeof was, "%s", ui_strings_code());
    static UiPerfStats S[UI_PERF_MODES];   // the docs pictures' numbers (large: not on the stack), in each language
    const char *const *languages;
    int nlangs = ui_strings_languages(&languages);
    static const float ZOOM[3] = {0.867f, 1.0f, 1.333f};   // menu-size small, medium, large
    static const float UNIT[3] = {0.78f, 0.9f, 1.2f}, EDGE[3] = {0.025f, 0.025f, 0.05f};   // Longshot's Auto size
    // 720p and 1440p (the owner's two checks), 1080p, 4K, and a 21:9 window
    static const uint32_t WIN[5][2] = {{1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160}, {2560, 1080}};
    UiList l = {0};
    for (int gz = 0; gz < nlangs * 3; gz++) {   // each language at each menu size
        const int g = gz / 3, z = gz % 3;
        ui_strings_language(languages[g]), ui_fonts_prefer(ui_strings_face());
        for (int mode = UI_PERF_FPS; mode < UI_PERF_MODES; mode++) ui_perf_fixed_stats(&S[mode], (UiPerfMode)mode);
        for (int w = 0; w < 5; w++) {
            ui_list_begin(&l, WIN[w][0], WIN[w][1], ZOOM[z]);
            const float W = (float)WIN[w][0], H = (float)WIN[w][1], m = roundf(H * EDGE[z]);
            CHECK(near(ui_perf_point(&l) * l.scale, H / 720.0f * UNIT[z]) && near(ui_perf_margin(&l) * l.scale, m));
            const float room = ui_perf_room(&l) * l.scale;
            for (int mode = UI_PERF_FPS; mode < UI_PERF_MODES; mode++) {
                UiRect r = ui_perf_rect(&l, &S[mode], (UiPerfMode)mode, UI_PERF_TOP_RIGHT, 0);
                CHECK(r.w > 0 && r.h > 0);
                CHECK(near(px_right(&l, r), W - m) && near(ui_to_px_y(&l, r.y), m));
                CHECK(ui_to_px_x(&l, r.x) >= m && px_bottom(&l, r) <= H - m + 1.0f);   // the whole column in the window
                // what the level draws stays in its column (its outlines and glyph tops within Longshot's room), and
                // it reaches the right margin: something is drawn in the column's last 3 px on the right
                ui_list_begin(&l, WIN[w][0], WIN[w][1], ZOOM[z]);
                ui_perf_draw(&l, &S[mode], (UiPerfMode)mode, UI_PERF_TOP_RIGHT, 0);
                float x0 = ui_to_px_x(&l, r.x), y0 = ui_to_px_y(&l, r.y), x1 = px_right(&l, r), y1 = px_bottom(&l, r);
                CHECK(l.ncmd > 0 && drawn_inside(&l, x0, y0, x1, y1, room));
                CHECK(!drawn_inside(&l, x0, y0 - room, x1 - 3.0f, y1 + room, 0));
                static UiPerfStats wide;
                wide = S[mode];
                widest_stats(&wide);
                wide.room = 1, wide.ping_ms = 1888, wide.stalled = 64;   // the room's line is drawn too
                for (int v = 0; v < 2; v++) {   // the docs' numbers, then the widest
                    ui_perf_layout_forget();
                    static UiPerfText texts[200];
                    int n = 0;
                    char what[96];
                    snprintf(what, sizeof what, "%s, %ux%u, size %d, level %d, %s values", languages[g], WIN[w][0],
                             WIN[w][1], z, mode, v ? "widest" : "docs'");
                    r = ui_perf_rect(&l, v ? &wide : &S[mode], (UiPerfMode)mode, UI_PERF_TOP_RIGHT, 0);
                    ui_list_begin(&l, WIN[w][0], WIN[w][1], ZOOM[z]);
                    ui_perf_texts_record(texts, 200, &n);
                    ui_perf_draw(&l, v ? &wide : &S[mode], (UiPerfMode)mode, UI_PERF_TOP_RIGHT, 0);
                    ui_perf_texts_record(NULL, 0, NULL);
                    CHECK(n > 0 && n < 200 && texts_apart(&l, texts, n, what));
                    // and every text stays in its column, give or take Longshot's room
                    x0 = ui_to_px_x(&l, r.x), x1 = px_right(&l, r);
                    CHECK(drawn_inside(&l, x0, y0, x1, px_bottom(&l, r), room));
                }
                r = ui_perf_rect(&l, &S[mode], (UiPerfMode)mode, UI_PERF_BOTTOM_LEFT, 0);
                CHECK(near(ui_to_px_x(&l, r.x), m) && near(px_bottom(&l, r), H - m));
            }
        }
    }
    ui_list_begin(&l, 1920, 1080, 1.0f);   // 1080 lines at the medium size: 1.35 px a point, 27 px from the edges
    UiRect r = ui_perf_rect(&l, &S[UI_PERF_DEV], UI_PERF_DEV, UI_PERF_TOP_RIGHT, 0);
    CHECK(near(px_right(&l, r), 1893.0f) && near(ui_to_px_y(&l, r.y), 27.0f));
    CHECK(near(ui_perf_point(&l), 1.35f));
    // over the open menu: the head alone (no graph) at the top right, 10 points under Longshot's banner: 76 px at
    // 1080 lines (52 units of 1.35 px are 70.2; the margin and 36 units 75.6), so 89.5 px from the top
    r = ui_perf_rect(&l, &S[UI_PERF_DEV], UI_PERF_DEV, UI_PERF_BOTTOM_LEFT, 1);
    CHECK(near(px_right(&l, r), 1893.0f) && near(r.y, 76.0f + 13.5f) && r.h < 50 * 1.35f);
    CHECK(ui_perf_rect(&l, &S[UI_PERF_FPS], UI_PERF_OFF, UI_PERF_TOP_RIGHT, 0).w == 0);
    static UiPerfStats none;   // no rate measured yet: nothing
    CHECK(ui_perf_rect(&l, &none, UI_PERF_DEV, UI_PERF_TOP_RIGHT, 0).w == 0);
    ui_list_free(&l);
    ui_perf_layout_forget();
    ui_strings_language(was), ui_fonts_prefer(ui_strings_face());
}

// ---- the golden picture: six screens, each with one level over a drawn court, on fixed numbers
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

// ---- the host's figures the monitor shows, each from the PC (never the console's): read through the run's own source
// and the platform's getters, each within the range a PC can have (perf-monitor.md#the-sources)
static volatile uint64_t g_burn;

static void t_host(Cpu *c) {
    (void)c;
    const UiPerfSource *src = ui_perf_source();
    char name[128];
    int named = plat_cpu_name(name, sizeof name);   // the processor's name: printable, not empty, not padded
    CHECK(named && name[0] != ' ' && strlen(name) < sizeof name - 1 && name[strlen(name) - 1] != ' ');
    for (const char *p = name; *p; p++) CHECK((unsigned char)*p >= 0x20);
    uint32_t n = src->cpus();   // the PC's logical processors (the console's are 6 for the game: not that)
    CHECK(n >= 1 && n <= 4096 && n == plat_cpu_count());
    uint64_t proc = 0, used = 0, total = 0;   // RAM: this process's private bytes, the PC's in use, its total
    CHECK(src->ram(&proc, &used, &total));
    CHECK(total >= (1ull << 30) && total <= (64ull << 40) && used > 0 && used <= total);
    CHECK(proc >= (1ull << 20) && proc <= used);
    uint64_t t0 = plat_now_ns(), c0 = src->process_cpu_ns();   // CPU time: spun 50 ms, it grew by about that
    while (plat_now_ns() - t0 < 50000000ull) g_burn++;
    uint64_t t1 = plat_now_ns(), c1 = src->process_cpu_ns();
    CHECK(c1 > c0 && c1 - c0 >= 20000000ull && c1 - c0 <= (t1 - t0) * n + 20000000ull);
    uint64_t vu = 0, vb = 0;   // the GPU's memory: told only with a Vulkan device; then a GPU's sizes
    if (src->gpu_memory(&vu, &vb)) CHECK(vb >= (256ull << 20) && vb <= (1ull << 40) && vu <= vb * 2);
    PlatDisplay display = plat_window_display(NULL);
    CHECK(!display.refresh_mhz && !display.min_mhz && !display.max_mhz && display.vrr == PLAT_VRR_UNKNOWN);
    rt_log("self-test: the monitor's host figures: CPU \"%s\", %u logical processors; RAM %.2f GiB of the process, "
           "%.2f of %.2f GiB in use; %.1f ms of CPU in %.1f ms", name, n, proc / 1073741824.0, used / 1073741824.0,
           total / 1073741824.0, (c1 - c0) / 1e6, (t1 - t0) / 1e6);
}

const SelfTest st_perf[] = {
    {"perf-ring", NULL, t_ring},
    {"perf-ring-race", NULL, t_ring_race},
    {"perf-model", NULL, t_model},
    {"perf-place", NULL, t_place},
    {"perf-parts", NULL, t_parts},
    {"perf-golden", NULL, t_golden},
    {"perf-host", NULL, t_host},
    {NULL, NULL, NULL},
};
