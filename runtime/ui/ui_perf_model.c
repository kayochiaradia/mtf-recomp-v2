// The performance monitor's model (see ui_perf_model.h). doc: docs/dev/reference/perf-monitor.md#what-each-number-means
#include "ui_perf_model.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MS 1000000ull
#define TEXTS_NS (250 * MS)        // the texts change four times a second: a number a reader can follow
#define SLOW_NS (500 * MS)         // the machine lines twice a second (a thread list costs a system call or two)
#define HALF_NS (500 * MS)         // the rate and the means: the last half second
#define LOWS_NS (30000 * MS)       // the lows: the last 30 s
#define GRAPH_NS ((uint64_t)(UI_PERF_GRAPH_S * 1e9))

static const char *const MODES[UI_PERF_MODES] = {"off", "fps", "frametime", "graph", "full"};
static const char *const CORNERS[4] = {"top-left", "top-right", "bottom-left", "bottom-right"};

UiPerfMode ui_perf_mode_of(const char *value) {
    for (int i = 0; i < UI_PERF_MODES && value; i++)
        if (!strcmp(value, MODES[i])) return (UiPerfMode)i;
    return UI_PERF_OFF;
}

const char *ui_perf_mode_name(UiPerfMode m) { return m >= 0 && m < UI_PERF_MODES ? MODES[m] : MODES[0]; }

UiPerfCorner ui_perf_corner_of(const char *value) {
    for (int i = 0; i < 4 && value; i++)
        if (!strcmp(value, CORNERS[i])) return (UiPerfCorner)i;
    return UI_PERF_TOP_RIGHT;
}

const char *ui_perf_corner_name(UiPerfCorner c) { return c >= 0 && c < 4 ? CORNERS[c] : CORNERS[1]; }

int ui_perf_model_init(UiPerfModel *m) {
    memset(m, 0, sizeof *m);
    m->frames = malloc(PERF_FRAMES * sizeof *m->frames);
    m->sorted = malloc(PERF_FRAMES * sizeof *m->sorted);
    m->prev = malloc(UI_PERF_MAX_THREADS * sizeof *m->prev);
    m->cur = malloc(UI_PERF_MAX_THREADS * sizeof *m->cur);
    if (m->frames && m->sorted && m->prev && m->cur) return 1;
    ui_perf_model_free(m);
    return 0;
}

void ui_perf_model_free(UiPerfModel *m) {
    free(m->frames), free(m->sorted), free(m->prev), free(m->cur);
    memset(m, 0, sizeof *m);
}

void ui_perf_model_reset(UiPerfModel *m) {
    m->nprev = m->have_texts = m->have_slow = 0;
    m->npipes = m->pipes_head = m->nticks_all = m->ticks_head = 0;
    memset(&m->s, 0, sizeof m->s);
}

static int by_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

// The value p of the way up sorted v (the nearest-rank percentile: the smallest value at least p of them reach).
static float rank(const float *v, int n, double p) {
    int i = (int)ceil(p * (double)n) - 1;
    return v[i < 0 ? 0 : i >= n ? n - 1 : i];
}

// The rate, the means and the lows. doc: docs/dev/reference/perf-monitor.md#what-each-number-means
static void texts(UiPerfModel *m, const UiPerfSource *src, int n, uint64_t now) {
    UiPerfStats *s = &m->s;
    const PerfFrame *f = m->frames;
    uint64_t gap = 0, cpu = 0, proc = 0;
    double gpu = 0;
    int k = 0, ncpu = 0, ngpu = 0, all_cpu = 1;
    for (int i = n - 1; i >= 0 && f[i].at_ns + HALF_NS > now; i--, k++) {
        gap += f[i].gap_ns, proc += f[i].proc_ns;
        if (f[i].cpu_ns != PERF_NO_CPU) cpu += f[i].cpu_ns, ncpu++;
        else all_cpu = 0;   // a frame of another thread: no mean of some frames passed off as the game thread's
        float g = src->gpu_ms(f[i].frame);
        if (g >= 0) gpu += g, ngpu++;
    }
    s->have = n > 0, s->frames = k;
    // The frame being made now counts once it is late: a game that stops presenting shows a falling rate, not the
    // last half second's.
    uint64_t open = n && now > f[n - 1].at_ns ? now - f[n - 1].at_ns : 0;
    double ms = k ? (double)gap / k / 1e6 : (double)open / 1e6;
    if (k && (double)open / 1e6 > ms * 1.5) ms = ((double)gap + (double)open) / (k + 1) / 1e6;
    s->frame_ms = (float)ms;
    s->fps = ms > 0 ? (float)(1000.0 / ms) : 0;
    s->gpu_ms = ngpu ? (float)(gpu / ngpu) : -1.0f;
    s->thread_ms = ncpu && all_cpu ? (float)((double)cpu / ncpu / 1e6) : -1.0f;
    s->cores = gap ? (float)((double)proc / (double)gap) : 0;
    int nl = 0;
    for (int i = n - 1; i >= 0 && f[i].at_ns + LOWS_NS > now; i--)
        if (f[i].gap_ns) m->sorted[nl++] = (float)((double)f[i].gap_ns / 1e6);
    qsort(m->sorted, (size_t)nl, sizeof *m->sorted, by_float);
    s->low1_ms = nl >= 100 ? rank(m->sorted, nl, 0.99) : -1.0f;      // at least 1 frame in the 1%
    s->low01_ms = nl >= 1000 ? rank(m->sorted, nl, 0.999) : -1.0f;   // at least 1 frame in the 0.1%
}

// The graph's top: the next of a few steps above the four seconds' 95th percentile, so a lone spike is marked at
// the top instead of flattening every other bar.
static void scale(UiPerfModel *m) {
    static const float STEPS[] = {25.0f, 33.3f, 50.0f, 100.0f, 200.0f, 500.0f};
    UiPerfStats *s = &m->s;
    int nb = s->nbars;
    for (int i = 0; i < nb; i++) m->sorted[i] = s->bars[i].ms;
    qsort(m->sorted, (size_t)nb, sizeof *m->sorted, by_float);
    float want = nb ? rank(m->sorted, nb, 0.95) * 1.2f : 0;
    s->top_ms = STEPS[sizeof STEPS / sizeof STEPS[0] - 1];
    for (unsigned i = 0; i < sizeof STEPS / sizeof STEPS[0]; i++)
        if (STEPS[i] >= want) {
            s->top_ms = STEPS[i];
            break;
        }
}

static void graph(UiPerfModel *m, const UiPerfSource *src, int n, uint64_t now, int gpu) {
    UiPerfStats *s = &m->s;
    int first = n;
    while (first > 0 && m->frames[first - 1].at_ns + GRAPH_NS > now) first--;
    if (n - first > UI_PERF_BARS) first = n - UI_PERF_BARS;
    s->nbars = 0;
    for (int i = first; i < n; i++) {
        const PerfFrame *f = &m->frames[i];
        float x1 = f->at_ns < now ? (float)((double)(now - f->at_ns) / 1e9) : 0.0f;
        float x0 = x1 + (float)((double)f->gap_ns / 1e9);
        if (x0 > UI_PERF_GRAPH_S) x0 = UI_PERF_GRAPH_S;
        s->bars[s->nbars++] = (UiPerfBar){x0, x1, (float)((double)f->gap_ns / 1e6), gpu ? src->gpu_ms(f->frame) : -1.0f};
    }
}

// The pipeline count at every full-mode update: ticks where it grew, and how many in the last four seconds.
static void pipelines(UiPerfModel *m, const UiPerfSource *src, uint64_t now) {
    enum { N = sizeof m->pipes / sizeof m->pipes[0] };
    uint64_t made = src->pipelines();
    if (m->npipes) {
        uint64_t last = m->pipes[(m->pipes_head + N - 1) % N].made;
        if (made > last) {
            m->tick_at[m->ticks_head] = now;
            m->ticks_head = (m->ticks_head + 1) % UI_PERF_TICKS;
            if (m->nticks_all < UI_PERF_TICKS) m->nticks_all++;
        }
    }
    m->pipes[m->pipes_head].at = now, m->pipes[m->pipes_head].made = made;
    m->pipes_head = (m->pipes_head + 1) % N;
    if (m->npipes < N) m->npipes++;
    uint64_t oldest = made;   // the count four seconds ago (or at the oldest sample kept)
    for (int i = 0; i < m->npipes; i++) {
        int k = (m->pipes_head + N - m->npipes + i) % N;
        if (m->pipes[k].at + GRAPH_NS >= now) {
            oldest = m->pipes[k].made;
            break;
        }
    }
    UiPerfStats *s = &m->s;
    s->pipes_total = made, s->pipes_recent = (uint32_t)(made - oldest);
    s->nticks = 0;
    for (int i = 0; i < m->nticks_all; i++) {
        uint64_t at = m->tick_at[(m->ticks_head + UI_PERF_TICKS - m->nticks_all + i) % UI_PERF_TICKS];
        if (at + GRAPH_NS > now) s->ticks[s->nticks++] = (float)((double)(now - at) / 1e9);
    }
}

// The busiest threads since the last sample: each one's CPU time over the wall time between the two samples. The
// threads with no name (a driver's, the system's) are summed into one entry with an empty name.
static void threads(UiPerfModel *m, const UiPerfSource *src, uint64_t now) {
    UiPerfStats *s = &m->s;
    int n = src->threads(m->cur, UI_PERF_MAX_THREADS);
    if (n < 0) {
        s->nthreads = 0, m->nprev = 0;
        return;
    }
    if (m->nprev && now > m->prev_at) {
        double dt = (double)(now - m->prev_at);
        UiPerfShare top[UI_PERF_THREADS + 1], other = {"", 0};
        int nt = 0;
        for (int i = 0; i < n; i++) {
            const UiPerfThread *t = &m->cur[i];
            uint64_t before = 0;
            int seen = 0;
            for (int j = 0; j < m->nprev && !seen; j++)
                if (m->prev[j].id == t->id) before = m->prev[j].cpu_ns, seen = 1;
            if (!seen || t->cpu_ns < before) continue;   // new since the last sample: its share shows next time
            float pct = (float)((double)(t->cpu_ns - before) / dt * 100.0);
            if (!t->name[0]) {
                other.pct += pct;
                continue;
            }
            UiPerfShare e;
            memcpy(e.name, t->name, sizeof e.name);
            e.pct = pct;
            int at = nt;
            while (at > 0 && top[at - 1].pct < pct) at--;
            if (at < UI_PERF_THREADS) {
                memmove(&top[at + 1], &top[at], sizeof *top * (size_t)(nt - at));
                top[at] = e;
                if (nt < UI_PERF_THREADS) nt++;
            }
        }
        if (other.pct > 0) {   // the unnamed ones take a place when they are busier than a named one
            int at = nt;
            while (at > 0 && top[at - 1].pct < other.pct) at--;
            if (at < UI_PERF_THREADS) {
                memmove(&top[at + 1], &top[at], sizeof *top * (size_t)(nt - at));
                top[at] = other;
                if (nt < UI_PERF_THREADS) nt++;
            }
        }
        memcpy(s->threads, top, sizeof *top * (size_t)nt);
        s->nthreads = nt;
    }
    UiPerfThread *t = m->prev;
    m->prev = m->cur, m->cur = t;
    m->nprev = n, m->prev_at = now;
}

static void slow(UiPerfModel *m, const UiPerfSource *src, uint64_t now) {
    UiPerfStats *s = &m->s;
    s->ram_known = src->ram(&s->ram_game, &s->ram_used, &s->ram_total);
    s->vram_known = src->gpu_memory(&s->vram_used, &s->vram_budget);
    s->cpus = src->cpus();
    threads(m, src, now);
    s->sampled = 1;
}

void ui_perf_model_update(UiPerfModel *m, const UiPerfSource *src, UiPerfMode mode, uint64_t now) {
    if (mode <= UI_PERF_OFF || mode >= UI_PERF_MODES) return;
    int n = src->frames(m->frames, PERF_FRAMES);
    if (mode >= UI_PERF_GRAPH) graph(m, src, n, now, mode == UI_PERF_FULL);
    if (mode == UI_PERF_FULL) pipelines(m, src, now);
    if (!m->have_texts || now - m->texts_at >= TEXTS_NS) {
        texts(m, src, n, now);
        if (mode >= UI_PERF_GRAPH) scale(m);
        m->have_texts = 1, m->texts_at = now;
    }
    if (mode == UI_PERF_FULL && (!m->have_slow || now - m->slow_at >= SLOW_NS)) {
        slow(m, src, now);
        m->have_slow = 1, m->slow_at = now;
    }
}
