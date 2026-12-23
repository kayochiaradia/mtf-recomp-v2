// Where a frame's replay and GPU time goes, by kind of render pass. Off by default: a clock read and a timestamp at each
// edge of a pass, and the timestamps wait for the work before them (the pass's own full barrier did already).
// doc: docs/dev/reference/vk-backend.md#time-per-kind-of-pass
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "vk_pass_stats.h"

int vk_pass_stats_on;

enum { KINDS = 64, PASSES = 256, PLACES = 8 };
// A kind of pass: its targets. The replay thread writes all but the GPU's sums.
typedef struct {
    uint32_t colours, depth, layers, w, h;
    uint64_t passes, draws, ns, reports, between, written_reads;
    uint32_t read_w, read_h, read_format, read_depth;   // the first texture read that the GPU had written
    uint64_t gpu_passes;
    double gpu_ms;
    uint32_t at, now[PLACES];                           // this frame's passes so far, and their draws by position
    uint64_t frames, place_draws[PLACES], place_passes[PLACES];   // the last place: that one and all after it
    double share;                                       // per frame, the part of the draws in its largest pass; summed
} Kind;
static Kind g_kind[KINDS];
static int g_nkind;
static uint64_t g_lost;                       // passes of kinds past the table

typedef struct VkPassLog { VkQueryPool qp; uint32_t n; uint8_t kind[PASSES]; struct VkPassLog *next; } VkPassLog;
static VkPassLog *g_free;                     // under g_lock
static PlatMutex g_lock;                      // a leaf

static Kind *g_open;                          // the open pass (NULL: none, or not counted)
static int g_last = -1;                       // the kind of the pass before
static uint64_t g_since, g_draws, g_reports;  // when it opened, the job's draws then; reports since the last pass
static uint64_t g_job_t0, g_job_ns, g_jobs, g_in_ns, g_untimed;
static int g_timed;                           // the open pass's first timestamp is written

static int kind_of(const VkRec *r, uint32_t w, uint32_t h, uint32_t layers) {
    Kind k = {.depth = r->depth != NULL, .layers = layers, .w = w, .h = h};
    for (int i = 0; i < 8; i++) k.colours += r->color[i] != NULL;
    for (int i = 0; i < g_nkind; i++) {
        const Kind *o = &g_kind[i];
        if (o->colours == k.colours && o->depth == k.depth && o->layers == layers && o->w == w && o->h == h) return i;
    }
    if (g_nkind == KINDS) return -1;
    g_kind[g_nkind] = k;
    return g_nkind++;
}

static VkPassLog *log_of(VkJob *j, VkCommandBuffer cb) {
    if (j->passes) return j->passes;
    plat_mutex_lock(&g_lock);
    VkPassLog *l = g_free;
    if (l) g_free = l->next;
    plat_mutex_unlock(&g_lock);
    if (!l && !(l = calloc(1, sizeof *l))) return NULL;
    if (!l->qp) l->qp = vk_gputime_pool_of(2 * PASSES);
    l->n = 0;
    if (l->qp) vkCmdResetQueryPool(cb, l->qp, 0, 2 * PASSES);
    return j->passes = l;
}

void vk_pass_job(uint64_t begun_ns) {
    if (begun_ns) g_job_t0 = begun_ns, g_last = -1, g_reports = 0;
    else g_job_ns += plat_now_ns() - g_job_t0, g_jobs++;
}

void vk_pass_open(const VkRec *r, uint32_t w, uint32_t h, uint32_t layers) {
    int k = kind_of(r, w, h, layers);
    g_open = k < 0 ? NULL : &g_kind[k];
    if (!g_open) {
        g_lost++, g_last = -1, g_reports = 0;
        return;
    }
    if (g_last == k) g_open->between += g_reports;
    g_last = k, g_reports = 0;
    g_open->passes++;
    VkPassLog *l = log_of(r->job, r->cb);
    g_timed = l && l->qp && l->n < PASSES;
    g_untimed += !g_timed;
    if (g_timed) {
        l->kind[l->n] = (uint8_t)k;
        vkCmdWriteTimestamp2(r->cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, l->qp, 2 * l->n);
    }
    g_draws = r->draws, g_since = plat_now_ns();
}

void vk_pass_close(const VkRec *r) {
    if (!g_open) return;
    if (g_timed) {
        VkPassLog *l = r->job->passes;
        vkCmdWriteTimestamp2(r->cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, l->qp, 2 * l->n + 1);
        l->n++;
    }
    uint64_t ns = plat_now_ns() - g_since;
    g_open->ns += ns, g_in_ns += ns, g_open->draws += r->draws - g_draws;
    g_open->now[g_open->at < PLACES ? g_open->at : PLACES - 1] += (uint32_t)(r->draws - g_draws);
    g_open->at++;
    g_open = NULL;
}

// doc: docs/dev/reference/vk-backend.md#time-per-kind-of-pass
void vk_pass_frame(void) {
    for (int i = 0; i < g_nkind; i++) {
        Kind *k = &g_kind[i];
        uint64_t all = 0, most = 0;
        for (uint32_t p = 0; p < PLACES && p < k->at; p++) {
            all += k->now[p], k->place_draws[p] += k->now[p], k->place_passes[p]++;
            if (k->now[p] > most) most = k->now[p];
        }
        if (all) k->frames++, k->share += (double)most / (double)all;
        memset(k->now, 0, sizeof k->now), k->at = 0;
    }
}

void vk_pass_sample(const VkTexView *v) {
    if (!g_open || !vk_tex_is_written(v->tex)) return;
    if (!g_open->written_reads++)
        g_open->read_w = v->width, g_open->read_h = v->height, g_open->read_format = (uint32_t)v->format,
        g_open->read_depth = v->depth;
}

void vk_pass_report(void) {
    if (g_open) g_open->reports++;
    else g_reports++;
}

void vk_pass_done(VkJob *j) {
    VkPassLog *l = j->passes;
    uint64_t t[2 * PASSES];
    if (l->n && vkGetQueryPoolResults(g_vk.dev, l->qp, 0, 2 * l->n, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
        for (uint32_t i = 0; i < l->n; i++)
            g_kind[l->kind[i]].gpu_ms += vk_gputime_ms(t[2 * i], t[2 * i + 1]), g_kind[l->kind[i]].gpu_passes++;
    j->passes = NULL;
    plat_mutex_lock(&g_lock);
    l->next = g_free, g_free = l;
    plat_mutex_unlock(&g_lock);
}

void vk_pass_start(void) {
    vk_pass_stats_on = cfg_bool("vk-pass-stats");
    memset(g_kind, 0, sizeof g_kind);
    g_nkind = 0, g_open = NULL, g_last = -1;
    g_lost = g_reports = g_job_ns = g_jobs = g_in_ns = g_untimed = 0;
}

static int longer(const void *a, const void *b) {
    const Kind *x = a, *y = b;
    return (x->ns < y->ns) - (x->ns > y->ns);
}

// The draws of each pass of a frame, by its place among those of its kind: whether one pass holds most of them.
static void log_places(const Kind *k) {
    char line[200];
    int n = 0;
    for (int p = 0; p < PLACES && k->place_passes[p] && n < (int)sizeof line - 32; p++)
        n += snprintf(line + n, sizeof line - (size_t)n, "%s%.1f%s", p ? ", " : "",
                      (double)k->place_draws[p] / (double)k->place_passes[p], p == PLACES - 1 ? " (and after)" : "");
    if (n)
        rt_log("vk passes:     draws of a frame's first of them, second, ..., on average: %s; the largest holds %.0f %% "
               "of the frame's (%llu frames)", line, 100.0 * k->share / (double)k->frames, (unsigned long long)k->frames);
}

void vk_pass_log(void) {
    while (g_free) {
        VkPassLog *l = g_free;
        g_free = l->next;
        if (l->qp) vkDestroyQueryPool(g_vk.dev, l->qp, NULL);
        free(l);
    }
    if (!vk_pass_stats_on || !g_jobs) return;
    rt_log("vk passes: %llu submissions recorded in %.1f ms, %.1f ms of it inside passes; by kind, the longest to record "
           "first (%llu passes of more kinds, %llu without a GPU time)", (unsigned long long)g_jobs, (double)g_job_ns / 1e6,
           (double)g_in_ns / 1e6, (unsigned long long)g_lost, (unsigned long long)g_untimed);
    qsort(g_kind, (size_t)g_nkind, sizeof *g_kind, longer);
    for (int i = 0; i < g_nkind; i++) {
        const Kind *k = &g_kind[i];
        const char *what = !k->colours ? k->layers > 1 ? "shadow cascades (depth only, layered)" : "depth only"
                           : k->colours > 1 ? "several colours" : k->depth ? "one colour with depth" : "one colour";
        rt_log("vk passes:   %s %ux%u, %u layers, %u colours%s: %llu passes, %llu draws; replay %.1f ms (%.2f us a draw); "
               "GPU %.1f ms (%llu passes timed)", what, k->w, k->h, k->layers, k->colours, k->depth ? " and depth" : "",
               (unsigned long long)k->passes, (unsigned long long)k->draws, (double)k->ns / 1e6,
               k->draws ? (double)k->ns / 1e3 / (double)k->draws : 0.0, k->gpu_ms, (unsigned long long)k->gpu_passes);
        if (k->frames && k->depth && k->draws >= 16 * k->passes) log_places(k);
        if (!k->colours || k->reports || k->between) {
            char first[80] = "";
            if (k->written_reads)
                snprintf(first, sizeof first, " (the first %ux%u, VkFormat %u%s)", k->read_w, k->read_h, k->read_format,
                         k->read_depth ? ", a depth texture" : "");
            rt_log("vk passes:     reports and events: %llu while it is open, %llu between two of them; %llu bindings of "
                   "textures the GPU wrote%s", (unsigned long long)k->reports, (unsigned long long)k->between,
                   (unsigned long long)k->written_reads, first);
        }
    }
}
