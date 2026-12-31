// The performance monitor's model (see ui_perf_model.h): Longshot's FPS counter's numbers, each by the rule its source
// gives (docs/research/perf-monitor-longshot.md), on v2's own counters.
// doc: docs/dev/reference/perf-monitor.md#what-each-number-means
#include "ui_perf_model.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_strings.h"
#include "ui_upscale.h"

#define MS 1000000ull
#define TEXTS_NS (250 * MS)    // the texts: four times a second
#define HALF_NS (500 * MS)     // the rate, the frame time, the GPU's time, the Dev lines: the last half second
#define LOW_NS (10000 * MS)    // the 1% low: the last 10 s
#define GRAPH_NS (4000 * MS)   // the graph's span: pipelines built and draws left out are counted over it
#define HOLD 0.75f             // the number moves once the rate is this far from it
#define GIB 1073741824.0
#define MIB 1048576.0

static const char *const MODES[UI_PERF_MODES] = {"off", "fps", "frametime", "graph", "breakdown", "dev"};
static const char *const CORNERS[UI_PERF_CORNERS] = {"top-right", "top-left", "bottom-right", "bottom-left"};

UiPerfMode ui_perf_mode_of(const char *value) {
    for (int i = 0; i < UI_PERF_MODES && value; i++)
        if (!strcmp(value, MODES[i])) return (UiPerfMode)i;
    return UI_PERF_OFF;
}

const char *ui_perf_mode_name(UiPerfMode m) { return m >= 0 && m < UI_PERF_MODES ? MODES[m] : MODES[0]; }

UiPerfCorner ui_perf_corner_of(const char *value) {
    for (int i = 0; i < UI_PERF_CORNERS && value; i++)
        if (!strcmp(value, CORNERS[i])) return (UiPerfCorner)i;
    return UI_PERF_TOP_RIGHT;
}

const char *ui_perf_corner_name(UiPerfCorner c) { return c >= 0 && c < UI_PERF_CORNERS ? CORNERS[c] : CORNERS[0]; }

int ui_perf_model_init(UiPerfModel *m) {
    memset(m, 0, sizeof *m);
    m->frames = malloc(PERF_FRAMES * sizeof *m->frames);
    m->sorted = malloc(PERF_FRAMES * sizeof *m->sorted);
    if (m->frames && m->sorted) return 1;
    ui_perf_model_free(m);
    return 0;
}

void ui_perf_model_free(UiPerfModel *m) {
    free(m->frames), free(m->sorted);
    memset(m, 0, sizeof *m);
}

void ui_perf_model_reset(UiPerfModel *m) {
    PerfFrame *f = m->frames;
    float *s = m->sorted;
    memset(m, 0, sizeof *m);
    m->frames = f, m->sorted = s;
}

// ---- Longshot's rules
int ui_perf_steady(int shown, float rate) {
    if (!(rate > 0)) return 0;
    return shown > 0 && fabsf(rate - (float)shown) < HOLD ? shown : (int)lroundf(rate);
}

int ui_perf_grade(float fps, float target_ms) {
    float want = target_ms > 0 ? 1000.0f / target_ms : 60.0f;
    return fps >= want * 0.95f ? 0 : fps >= want * 2.0f / 3.0f ? 1 : 2;
}

float ui_perf_graph_top(float target, float typical) {
    if (target <= 0) {
        float top = 4;
        while (top < typical * 1.5f && top < 100) top *= 2;
        return top < 100 ? top : 100;
    }
    float top = 2 * target, most = 4 * target;
    while (top < typical * 1.1f && top < most) top *= 2;
    return top < most ? top : most;
}

static void cut(char *s, const char *mark) {
    for (char *at; (at = strstr(s, mark));) memmove(at, at + strlen(mark), strlen(at + strlen(mark)) + 1);
}

static int ends(const char *s, const char *w) {
    size_t n = strlen(s), k = strlen(w);
    return n > k && !strcmp(s + n - k, w);
}

void ui_perf_hardware_name(char *out, unsigned long n, const char *raw, int cpu) {
    char t[256];
    snprintf(t, sizeof t, "%s", raw ? raw : "");
    cut(t, "(R)"), cut(t, "(TM)"), cut(t, "(tm)");
    size_t k = strlen(t);
    if (cpu) {
        char *at = strstr(t, " @ ");
        if (at) *at = 0;
        while ((k = strlen(t)) && t[k - 1] == ' ') t[k - 1] = 0;
        if (ends(t, " Processor")) t[strlen(t) - 10] = 0;
        if (ends(t, " CPU")) t[strlen(t) - 4] = 0;
        char *sp = strrchr(t, ' ');
        if (sp && ends(t, "-Core")) *sp = 0;   // "6-Core": the count, not the name
    } else {
        while (k && t[k - 1] == ' ') t[--k] = 0;
        char *open = strstr(t, " (");
        for (char *o = open; o; o = strstr(o + 1, " (")) open = o;
        if (open && open > t && k && t[k - 1] == ')') *open = 0;   // the driver's note: the driver line says it
    }
    size_t o = 0;
    for (const char *p = t; *p && o + 1 < n; p++)   // single spaces, none at either end
        if (*p != ' ' || (o && out[o - 1] != ' ')) out[o++] = *p;
    while (o && out[o - 1] == ' ') o--;
    if (n) out[o] = 0;
}

// ---- the readings
static int by_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static int frames_since(const UiPerfModel *m, int n, uint64_t from, uint64_t now) {
    int k = 0;
    for (int i = n - 1; i >= 0 && m->frames[i].at_ns > from; i--) k += m->frames[i].at_ns <= now;
    return k;
}

// The number: the frames presented since the last reading over its time, read at a present once half a second
// passed, as Longshot reads its counter at the frame shown (so a steady 60 Hz reads 30 frames in 0.5 s, not 29 or 31
// by where the monitor's own wake falls); read at `now` when no present came for a second (the game stopped). The
// first reading starts the first half second. Held by ui_perf_steady.
static void rate(UiPerfModel *m, int n, uint64_t now) {
    uint64_t newest = n ? m->frames[n - 1].at_ns : 0, end;
    if (!m->rate_at) {
        m->rate_at = newest ? newest : now;
        return;
    }
    if (newest >= m->rate_at + HALF_NS) end = newest;
    else if (now >= m->rate_at + 2 * HALF_NS) end = now;
    else return;
    UiPerfStats *s = &m->s;
    s->fps = (float)(frames_since(m, n, m->rate_at, end) / ((double)(end - m->rate_at) / 1e9));
    s->rate = ui_perf_steady(s->rate, s->fps);
    s->shown = s->rate > 0;
    m->rate_at = end;
}

// Its parts add up to the frame's time, so one that was measured has some.
static int measured(const FrameParts *p) {
    for (int i = 0; i < FRAME_PARTS; i++)
        if (p->part_us[i]) return 1;
    return 0;
}

// The frame time and the GPU's time over the half second, the 1% low over 10 s, pipelines built and draws left out
// over 4 s; for the log, the presenting thread's CPU a frame and the process's.
static void texts(UiPerfModel *m, const UiPerfSource *src, int n, uint64_t now) {
    UiPerfStats *s = &m->s;
    uint64_t gap = 0, cpu = 0, proc = 0;
    double gpu = 0;
    int k = 0, nl = 0, ngpu = 0, ncpu = 0, all_cpu = 1, nparts = 0;
    double part[FRAME_PARTS] = {0}, replay[REPLAY_PARTS] = {0};
    for (int i = n - 1; i >= 0; i--) {
        const PerfFrame *f = &m->frames[i];
        uint64_t age = now > f->at_ns ? now - f->at_ns : 0;
        if (age >= LOW_NS) break;
        if (!f->gap_ns) continue;   // the run's first present: no time
        m->sorted[nl++] = (float)((double)f->gap_ns / 1e6);
        if (age >= HALF_NS) continue;
        k++, gap += f->gap_ns, proc += f->proc_ns;
        if (f->cpu_ns != PERF_NO_CPU) cpu += f->cpu_ns, ncpu++;
        else all_cpu = 0;   // a frame of another thread: no mean of some frames passed off as one thread's
        float g = src->gpu_ms(f->frame);
        if (g >= 0) gpu += g, ngpu++;
        if (!measured(&f->parts)) continue;
        nparts++;
        for (int i = 0; i < FRAME_PARTS; i++) part[i] += f->parts.part_us[i];
        for (int i = 0; i < REPLAY_PARTS; i++) replay[i] += f->parts.replay_us[i];
    }
    s->room = src->room(&s->ping_ms, &s->stalled);
    s->have_parts = nparts > 0;
    for (int i = 0; i < FRAME_PARTS; i++) s->part_ms[i] = nparts ? (float)(part[i] / nparts / 1e3) : -1.0f;
    for (int i = 0; i < REPLAY_PARTS; i++) s->replay_ms[i] = nparts ? (float)(replay[i] / nparts / 1e3) : -1.0f;
    s->have_ms = k > 0;
    s->frame_ms = k ? (float)((double)gap / k / 1e6) : 0;
    s->gpu_ms = ngpu ? (float)(gpu / ngpu) : -1.0f;
    s->thread_ms = ncpu && all_cpu ? (float)((double)cpu / ncpu / 1e6) : -1.0f;
    s->cores = gap ? (float)((double)proc / (double)gap) : 0;
    if (nl) {   // the slowest max(1, n/100 rounded up), their mean
        qsort(m->sorted, (size_t)nl, sizeof *m->sorted, by_float);
        int slow = (nl + 99) / 100;
        double sum = 0;
        for (int i = nl - slow; i < nl; i++) sum += m->sorted[i];
        s->low_ms = (float)(sum / slow);
    } else s->low_ms = -1.0f;
}

// The mean time a picture took to the display (Breakdown and up), every half second.
// doc: docs/dev/reference/perf-monitor.md#what-each-number-means
static void to_display(UiPerfModel *m, const UiPerfSource *src, uint64_t now) {
    if (m->parts_at && now >= m->parts_at && now - m->parts_at < HALF_NS) return;
    GfxPerfCounters c = {0}, *l = &m->parts_last;
    int got = src->counters(&c), again = got && m->parts_at && now >= m->parts_at && now - m->parts_at <= 2000 * MS;
    m->s.neural_ms = got ? c.neural_ms : -1.0f;
    m->s.shown_ms = again && c.shown > l->shown ? (float)((double)(c.shown_ns - l->shown_ns) / 1e6 / (double)(c.shown - l->shown)) : -1.0f;
    *l = c, m->parts_at = now;
}

// A slot's entry, emptied when it held an older slot's.
static UiPerfSlot *slot_of(UiPerfModel *m, uint64_t q) {
    UiPerfSlot *d = &m->slots[q % UI_PERF_KEEP];
    if (d->slot != q + 1) d->slot = q + 1, d->spike = d->marked = 0;
    return d;
}

// The counts at each update (Breakdown and Dev): what grew marks the filling column; their growth over the graph's
// 4 s is "Pipelines built" and "Draws left out".
static void sample(UiPerfModel *m, const UiPerfSource *src, uint64_t now) {
    enum { N = sizeof m->samples / sizeof m->samples[0] };
    GfxPerfCounters c = {0};
    UiPerfStats *s = &m->s;
    s->counts_known = src->counters(&c);
    uint64_t pipes = src->pipelines(), skipped = c.skipped;
    if (m->nsamples) {
        const UiPerfSample *last = &m->samples[(m->samples_head + N - 1) % N];
        if (pipes > last->pipes || skipped > last->skipped) slot_of(m, now / UI_PERF_SLOT_NS)->marked = 1;
    }
    m->samples[m->samples_head].at = now, m->samples[m->samples_head].pipes = pipes;
    m->samples[m->samples_head].skipped = skipped;
    m->samples_head = (m->samples_head + 1) % N;
    if (m->nsamples < N) m->nsamples++;
    uint64_t p0 = pipes, k0 = skipped;   // the counts 4 s ago (or at the oldest sample kept)
    for (int i = 0; i < m->nsamples; i++) {
        int j = (m->samples_head + N - m->nsamples + i) % N;
        if (m->samples[j].at + GRAPH_NS >= now) {
            p0 = m->samples[j].pipes, k0 = m->samples[j].skipped;
            break;
        }
    }
    s->pipelines_built = (uint32_t)(pipes - p0), s->left_out = (uint32_t)(skipped - k0);
}

// The graph's columns: each 62.5 ms slot's slowest frame, the slots counted from the clock's zero; the filling slot
// is not one yet. The scale goes up at once and down once the lower one held 2 s; a column's spike is decided once.
static void graph(UiPerfModel *m, int n, uint64_t now) {
    UiPerfStats *s = &m->s;
    uint64_t cur = now / UI_PERF_SLOT_NS, first = cur >= UI_PERF_KEEP - 1 ? cur - (UI_PERF_KEEP - 1) : 0;
    int nc = (int)(cur - first);
    float ms[UI_PERF_KEEP] = {0};
    int slowest[UI_PERF_KEEP] = {0};
    for (int i = n - 1; i >= 0; i--) {
        uint64_t q = m->frames[i].at_ns / UI_PERF_SLOT_NS;
        if (q < first) break;
        float v = (float)((double)m->frames[i].gap_ns / 1e6);
        if (q < cur && v > ms[q - first]) ms[q - first] = v, slowest[q - first] = i;
    }
    float typ[UI_PERF_KEEP], usual = 0;
    int nt = 0;
    for (int i = 0; i < nc; i++)
        if (ms[i] > 0) typ[nt++] = ms[i], usual += ms[i];
    usual = nt ? usual / (float)nt : 0;
    qsort(typ, (size_t)nt, sizeof *typ, by_float);
    float want = ui_perf_graph_top(s->target_ms, nt ? typ[(int)((float)nt * 0.9f)] : 0);
    if (want >= m->top_ms) m->top_ms = want, m->lower_since = 0;
    else if (!m->lower_since) m->lower_since = now;
    else if (now - m->lower_since >= 2000 * MS) m->top_ms = want, m->lower_since = 0;
    s->top_ms = m->top_ms;
    s->ncols = nc;
    for (int i = 0; i < nc; i++) {
        uint64_t q = first + (uint64_t)i;
        UiPerfSlot *d = slot_of(m, q);
        if (!d->spike && ms[i] > 0) {
            int spike = (ms[i] > 2 * s->target_ms && ms[i] > 1.5f * usual) || ms[i] > s->top_ms;
            d->spike = (uint8_t)(1 + spike);   // 1 decided: none; 2 decided: a dot
        }
        s->cols[i] = (UiPerfCol){(float)((double)(now - q * UI_PERF_SLOT_NS) / (double)UI_PERF_SLOT_NS), ms[i],
                                 (uint8_t)(d->spike == 2), d->marked, {{0}, {0}}};
        if (ms[i] > 0) s->cols[i].parts = m->frames[slowest[i]].parts;
    }
}

static void per_frame_line(char *b, size_t n, uint64_t moved, int frames) {
    if (frames <= 0) snprintf(b, n, "-");
    else snprintf(b, n, "%llu", (unsigned long long)((moved + (uint64_t)frames / 2) / (uint64_t)frames));
}

static void per_frame_ms(char *b, size_t n, uint64_t ns, int frames) {
    if (frames <= 0) snprintf(b, n, "-");
    else snprintf(b, n, "%.2f ms", (double)ns / 1e6 / frames);
}

// The footer's render lines in the menu's language (ui.perf.render.*): the game's picture and the window's, the share
// of the window's width it has, and any temporal scene drawn before the final stretch. doc:
// docs/dev/reference/perf-monitor.md#what-it-shows
static void render_lines(UiPerfStats *s, const GfxPerfCounters *c) {
    char w[16], h[16], ow[16], oh[16], share[16];
    int native = c->in_w == c->out_w && c->in_h == c->out_h;
    snprintf(w, sizeof w, "%u", c->in_w), snprintf(h, sizeof h, "%u", c->in_h);
    snprintf(ow, sizeof ow, "%u", c->out_w), snprintf(oh, sizeof oh, "%u", c->out_h);
    snprintf(share, sizeof share, "%u", (200u * c->in_w + c->out_w) / (2u * c->out_w));
    if (native) ui_strf(s->render[0], sizeof s->render[0], "ui.perf.render.native", "w", w, "h", h, NULL);
    else
        ui_strf(s->render[0], sizeof s->render[0], "ui.perf.render.scaled", "w", w, "h", h, "out_w", ow, "out_h", oh,
                "share", share, NULL);
    if (ui_upscale_frame(s->render[1], sizeof s->render[1])) return;
    static const char *const levels[] = {"", "setting.smaa.choice.low", "setting.smaa.choice.medium", "setting.smaa.choice.high"};
    char method[64];
    if (c->smaa >= 1 && c->smaa <= 3) snprintf(method, sizeof method, "SMAA %s", ui_str(levels[c->smaa]));
    else snprintf(method, sizeof method, "%s", c->fxaa ? "FXAA" : ui_str("ui.perf.off"));
    const char *waiting = ui_upscale_waiting();
    if (waiting) {
        ui_strf(s->render[1], sizeof s->render[1], "ui.perf.render.waiting", "engine", waiting, "aa", method, NULL);
        return;
    }
    ui_strf(s->render[1], sizeof s->render[1], "ui.perf.render.methods", "upscaling",
            ui_str(native ? "ui.perf.upscaling.off" : "ui.perf.upscaling.stretched"), "aa", method, NULL);
}

// One decimal of a size in GiB, as the Dev lines show it.
static const char *gb(char *b, size_t n, double bytes) {
    snprintf(b, n, "%.1f", bytes / GIB);
    return b;
}

// The Dev lines (every half second): the counters' growth since the last reading by the frames presented in that
// time; a first reading, or one after 2 s away, has no stretch yet: "-". VRAM, textures and pipelines are now's.
static void dev(UiPerfModel *m, const UiPerfSource *src, int n, uint64_t now) {
    if (m->have_dev && now >= m->dev_at && now - m->dev_at < HALF_NS) return;
    UiPerfStats *s = &m->s;
    GfxPerfCounters c = {0}, *l = &m->dev_last;
    int known = src->counters(&c);
    int first = !m->have_dev || now < m->dev_at || now - m->dev_at > 2000 * MS;
    double secs = first ? 0 : (double)(now - m->dev_at) / 1e9;
    int frames = first ? 0 : frames_since(m, n, m->dev_at, now);
    char(*t)[40] = s->dev;
    uint64_t used = 0, budget = 0;
    int vram = src->gpu_memory(&used, &budget);
    s->vram_over = vram && budget && used > budget;
    char a[16], b[16], d[16];
    if (!vram) snprintf(t[0], sizeof t[0], "-");
    else if (budget)
        ui_strf(t[0], sizeof t[0], "ui.perf.dev.vram.value", "used", gb(a, sizeof a, (double)used), "budget",
                gb(b, sizeof b, (double)budget), NULL);
    else snprintf(t[0], sizeof t[0], "%.1f GB", used / GIB);
    if (known) snprintf(t[1], sizeof t[1], "%llu, %.1f GB", (unsigned long long)c.textures, c.texture_bytes / GIB);
    else snprintf(t[1], sizeof t[1], "-");
    const uint64_t now_c[] = {c.draws, c.dispatches, c.passes}, was[] = {l->draws, l->dispatches, l->passes};
    for (int i = 0; i < 3; i++) per_frame_line(t[2 + i], sizeof t[0], now_c[i] - was[i], known ? frames : 0);
    if (known && frames > 0) {
        char draws[16], dispatches[16];
        per_frame_line(draws, sizeof draws, c.skipped - l->skipped, frames);
        per_frame_line(dispatches, sizeof dispatches, c.compute_skipped - l->compute_skipped, frames);
        snprintf(t[5], sizeof t[5], "%s / %s", draws, dispatches);
    } else snprintf(t[5], sizeof t[5], "-");
    if (known && secs > 0) snprintf(t[6], sizeof t[6], "%.1f MB/s", (double)(c.upload_bytes - l->upload_bytes) / MIB / secs);
    else snprintf(t[6], sizeof t[6], "-");
    snprintf(t[7], sizeof t[7], "%llu", (unsigned long long)src->pipelines());
    if (known && frames > 0)
        snprintf(t[UI_PERF_DEV_WRITES], sizeof t[0], "%.1f MB", (double)(c.write_back_bytes - l->write_back_bytes) / MIB / frames);
    else snprintf(t[UI_PERF_DEV_WRITES], sizeof t[0], "-");
    per_frame_ms(t[UI_PERF_DEV_SLOTS], sizeof t[0], c.slot_ns - l->slot_ns, known ? frames : 0);
    per_frame_ms(t[UI_PERF_DEV_SUBMITS], sizeof t[0], c.submit_ns - l->submit_ns, known ? frames : 0);
    uint64_t proc = 0, used_ram = 0, total = 0, cpu_ns = src->process_cpu_ns();
    if (src->ram(&proc, &used_ram, &total) && total)   // the PC's: this process's private RAM, the PC's in use of its total
        ui_strf(t[UI_PERF_DEV_RAM], sizeof t[0], "ui.perf.dev.ram.value", "process", gb(a, sizeof a, (double)proc),
                "used", gb(b, sizeof b, (double)used_ram), "total", gb(d, sizeof d, (double)total), NULL);
    else snprintf(t[UI_PERF_DEV_RAM], sizeof t[0], "-");
    uint32_t ncpu = src->cpus();   // this process's CPU time over the half second, of all the PC's logical processors
    if (secs > 0 && ncpu && cpu_ns >= m->dev_cpu_ns) {
        snprintf(a, sizeof a, "%.0f", 100.0 * (double)(cpu_ns - m->dev_cpu_ns) / 1e9 / secs / ncpu);
        snprintf(b, sizeof b, "%u", ncpu);
        ui_strf(t[UI_PERF_DEV_CPU], sizeof t[0], "ui.perf.dev.cpu.value", "share", a, "n", b, NULL);
    } else snprintf(t[UI_PERF_DEV_CPU], sizeof t[0], "-");
    m->dev_cpu_ns = cpu_ns;
    s->render[0][0] = s->render[1][0] = 0;
    if (known && c.in_w && c.in_h && c.out_w && c.out_h) render_lines(s, &c);
    const char *vrr = strstr(c.display, "  VRR ");   // one line did not fit the column (2026-12-22: cut at "F...")
    int cut = vrr ? (int)(vrr - c.display) : (int)strlen(c.display);
    snprintf(s->display[0], sizeof s->display[0], "%.*s", cut, c.display);
    snprintf(s->display[1], sizeof s->display[1], "%s", vrr ? vrr + 2 : "");
    *l = c;
    m->dev_at = now, m->have_dev = 1;
}

void ui_perf_model_update(UiPerfModel *m, const UiPerfSource *src, UiPerfMode mode, uint64_t now) {
    if (mode <= UI_PERF_OFF || mode >= UI_PERF_MODES) return;
    int n = src->frames(m->frames, PERF_FRAMES);
    GfxPerfCounters c = {0};   // Longshot's target: the rate asked for, or the PC display's with V-Sync when slower
    int pace = src->pace();
    float hz = pace > 0 ? (float)pace : UI_PERF_GAME_HZ;
    if (src->counters(&c) && c.vsync && c.refresh_hz && (float)c.refresh_hz < hz) hz = (float)c.refresh_hz;
    m->s.target_ms = 1000.0f / hz;
    m->s.framegen = c.framegen;
    rate(m, n, now);
    if (mode >= UI_PERF_BREAKDOWN) sample(m, src, now), to_display(m, src, now);
    if (mode >= UI_PERF_GRAPH) graph(m, n, now);
    if (!m->have_texts || now - m->texts_at >= TEXTS_NS) {
        texts(m, src, n, now);
        m->have_texts = 1, m->texts_at = now;
    }
    if (mode == UI_PERF_DEV) dev(m, src, n, now);
}
