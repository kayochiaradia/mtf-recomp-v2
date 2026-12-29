// The GPU's own time for each job (two timestamps around its command buffer) and the GPU work of each frame (the
// jobs between two presents). What the frame-time statistics need to name a slow frame's cause: the GPU, or the
// CPU side. A queue family without timestamps (timestampValidBits 0) measures nothing; the log says so.
// doc: docs/dev/reference/vk-present.md#frame-statistics
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/frame_parts.h"
#include "vk_int.h"
#include "vk_neural.h"

static int g_on = -1;                  // -1: not decided yet
static double g_period;                // ns per tick (VkPhysicalDeviceLimits::timestampPeriod)
static uint64_t g_mask;                // the valid bits
static uint64_t g_frame_ns, g_jobs, g_total_ns;
static uint64_t g_nopic_ns, g_nopic_jobs;   // submissions of steps without a picture (frame-pipeline.md#light-replay)
static float *g_frames;                // GPU ms of each frame
static uint32_t g_nframes, g_cap;
static VkQueryPool g_tr;               // --vk-trace's marks (below)
enum { RING = 1024 };
static float g_ring_ms[RING];          // the last frames' GPU work, by present number (vk_gputime_frame)
static uint64_t g_ring_frame[RING];
static void trace_read(void);

static int enabled(void) {
    if (g_on >= 0) return g_on;
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.pd, &n, NULL);
    VkQueueFamilyProperties q[32];
    if (n > 32) n = 32;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.pd, &n, q);
    uint32_t bits = g_vk.qfam < n ? q[g_vk.qfam].timestampValidBits : 0;
    g_period = g_vk.props.limits.timestampPeriod;
    g_mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
    g_on = bits > 0 && g_period > 0;
    if (!g_on) rt_log("vk gputime: the queue family has no timestamps: the GPU's time is not measured on this device");
    return g_on;
}

VkQueryPool vk_gputime_pool(void) { return vk_gputime_pool_of(2); }
double vk_gputime_ms(uint64_t from, uint64_t to) { return (double)((to - from) & g_mask) * g_period / 1e6; }

VkQueryPool vk_gputime_pool_of(uint32_t n) {
    if (!enabled()) return VK_NULL_HANDLE;
    VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, n, 0};
    VkQueryPool qp = VK_NULL_HANDLE;
    VK_CHECK(vkCreateQueryPool(g_vk.dev, &ci, NULL, &qp));
    return qp;
}

void vk_gputime_mark(VkCommandBuffer cb, VkQueryPool qp, int end) {
    if (!qp) return;
    if (!end) vkCmdResetQueryPool(cb, qp, 0, 2);
    vkCmdWriteTimestamp2(cb, end ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_2_NONE, qp, (uint32_t)end);
}

static int ticks(VkQueryPool qp, uint64_t *total) {
    uint64_t t[2];
    if (vkGetQueryPoolResults(g_vk.dev, qp, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return 0;
    *total += (t[1] - t[0]) & g_mask;
    return 1;
}

// Sum the parts of a job, excluding any idle interval while the CPU records the rest.
// doc: docs/dev/reference/vk-backend.md#early-submission
void vk_gputime_done(const VkQueryPool *qp, int parts, const VkJob *job) {
    uint64_t present = job->kind == VKJ_PRESENT ? job->present.frame + 1 : 0;
    uint64_t total = 0;
    int read = 0;
    while (read < parts && qp[read] && ticks(qp[read], &total)) read++;
    if (read == parts) {
        uint64_t ns = (uint64_t)((double)total * g_period);
        if (FRAME_LINK_ON()) frame_link_event((FrameLinkEvent){.event = "gpu", .link = job->link,
            .ns = plat_now_ns(), .job = job->seq, .gpu_ns = ns});
        g_frame_ns += ns, g_total_ns += ns, g_jobs++;
        if (job->kind == VKJ_SUBMIT && job->step && job->no_picture) g_nopic_ns += ns, g_nopic_jobs++;
    }
    if (!present || g_on != 1) return;
    if (g_tr) trace_read();
    if (g_nframes == g_cap) {
        g_cap = g_cap ? g_cap * 2 : 4096;
        float *f = realloc(g_frames, g_cap * sizeof *f);
        if (!f) return;
        g_frames = f;
    }
    g_frames[g_nframes++] = (float)(g_frame_ns / 1e6);
    g_ring_ms[present % RING] = (float)(g_frame_ns / 1e6), g_ring_frame[present % RING] = present;
    g_frame_ns = 0;
}

// The GPU work of the frame presented as number frame (once its present job completed); -1 when not measured.
float vk_gputime_frame(uint64_t frame) {
    return g_ring_frame[(frame + 1) % RING] == frame + 1 ? g_ring_ms[(frame + 1) % RING] : -1.0f;
}

// The performance monitor's read-only view (gfx_perf.h): the ring above and the pipelines made.
// doc: docs/dev/reference/perf-monitor.md#the-sources
static uint64_t perf_pipelines(void) {
    uint64_t made, failed, ns, max_ns, cache;
    vk_pipe_stats(&made, &failed, &ns, &max_ns, &cache);
    return made;
}

// The Dev level's counters: the draw counters, the textures, the pool write-backs, the picture's sizes.
static int perf_counters(GfxPerfCounters *c) {
    vk_exec_counts(&c->draws, &c->dispatches, &c->passes, &c->skipped, &c->compute_skipped);
    c->fxaa = vk_fxaa_drawn();
    c->smaa = vk_smaa_active();
    vk_tex_counts(&c->textures, &c->texture_bytes);
    c->upload_bytes = vk_tex_upload_total();
    int mode;
    uint64_t mirrors, copied;
    vk_pool_counts(&mode, &mirrors, &copied, &c->write_back_bytes);
    vk_present_sizes(&c->in_w, &c->in_h, &c->out_w, &c->out_h);
    vk_present_pace(c);
    vk_sync_counters(&c->record_ns, &c->game_wait_ns);
    c->slot_ns = frame_parts_replay_total(REPLAY_SLOT), c->submit_ns = frame_parts_replay_total(REPLAY_SUBMIT);
    c->neural_ms = vk_neural_ms();
    return 1;
}

const GfxPerf *vk_perf(void) {
    static const GfxPerf p = {"vulkan", vk_gputime_frame, perf_pipelines, perf_counters};
    return &p;
}

static int cmp_f(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

void vk_gputime_log(void) {
    if (g_on != 1 || !g_nframes) return;
    float *s = malloc(g_nframes * sizeof *s);
    if (!s) return;
    memcpy(s, g_frames, g_nframes * sizeof *s);
    qsort(s, g_nframes, sizeof *s, cmp_f);
    uint32_t over = 0;
    for (uint32_t i = 0; i < g_nframes; i++) over += s[i] > 16.7f;
    rt_log("vk gputime: GPU work a frame over %u frames: mean %.2f ms, p50 %.2f, p90 %.2f, p99 %.2f, max %.2f; %u frames "
           "over 16.7 ms of GPU work; %llu jobs, %.1f ms in all", g_nframes, g_total_ns / 1e6 / g_nframes,
           s[g_nframes / 2], s[g_nframes * 9 / 10], s[g_nframes * 99 / 100], s[g_nframes - 1], over,
           (unsigned long long)g_jobs, g_total_ns / 1e6);
    if (g_nopic_jobs)   // steps without a picture (frame-pipeline.md#light-replay): what their submissions cost the GPU
        rt_log("vk gputime: %llu of the jobs were submissions of steps without a picture: %.1f ms of GPU work in all "
               "(%.3f ms a job; the other jobs %.3f ms)", (unsigned long long)g_nopic_jobs, g_nopic_ns / 1e6,
               g_nopic_ns / 1e6 / (double)g_nopic_jobs,
               g_jobs > g_nopic_jobs ? (g_total_ns - g_nopic_ns) / 1e6 / (double)(g_jobs - g_nopic_jobs) : 0.0);
    free(s);
}

// ---- --vk-trace: a timestamp at each render pass and dispatch of the traced frame, the slowest logged once it ran
enum { TR_MAX = 4096 };
static int g_tr_n, g_tr_done;
static char (*g_tr_label)[96];

void vk_gputime_trace_mark(VkCommandBuffer cb, const char *label) {
    if (!vk_trace_full() || g_tr_done || g_tr_n >= TR_MAX || !enabled()) return;
    if (!g_tr) {
        VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, TR_MAX, 0};
        g_tr_label = calloc(TR_MAX, sizeof *g_tr_label);
        if (!g_tr_label || vkCreateQueryPool(g_vk.dev, &ci, NULL, &g_tr) != VK_SUCCESS) {
            g_tr_done = 1;
            return;
        }
        vkCmdResetQueryPool(cb, g_tr, 0, TR_MAX);
    }
    snprintf(g_tr_label[g_tr_n], sizeof g_tr_label[0], "%s", label);
    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_tr, (uint32_t)g_tr_n++);
}

static int cmp_desc(const void *a, const void *b) {
    const float *x = a, *y = b;
    return (x[0] < y[0]) - (x[0] > y[0]);
}

static void trace_read(void) {
    if (g_tr_done || g_tr_n < 2 || vk_trace_full()) return;
    g_tr_done = 1;
    uint64_t *t = calloc((size_t)g_tr_n, 8);
    float (*d)[2] = calloc((size_t)g_tr_n, sizeof *d);
    if (t && d && vkGetQueryPoolResults(g_vk.dev, g_tr, 0, (uint32_t)g_tr_n, (size_t)g_tr_n * 8, t, 8,
                                        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
        double total = 0;
        for (int i = 0; i + 1 < g_tr_n; i++) {   // the work after mark i, up to mark i + 1 (another job's start: idle too)
            d[i][0] = (float)((double)((t[i + 1] - t[i]) & g_mask) * g_period / 1e6), d[i][1] = (float)i;
            total += d[i][0];
        }
        rt_log("vk trace: GPU time between the frame's %d marks: %.2f ms from the first to the last; the longest:", g_tr_n,
               total);
        qsort(d, (size_t)g_tr_n - 1, sizeof *d, cmp_desc);
        for (int i = 0; i < 20 && i + 1 < g_tr_n; i++)
            rt_log("vk trace:   %7.3f ms after mark %4d: %s", d[i][0], (int)d[i][1], g_tr_label[(int)d[i][1]]);
    }
    free(t), free(d);
}

void vk_gputime_destroy(VkQueryPool qp) {
    if (qp) vkDestroyQueryPool(g_vk.dev, qp, NULL);
    if (qp) return;
    if (g_tr) vkDestroyQueryPool(g_vk.dev, g_tr, NULL), g_tr = VK_NULL_HANDLE;   // the end of the back end: all of it
    free(g_tr_label), free(g_frames);
    g_tr_label = NULL, g_frames = NULL, g_tr_n = g_tr_done = 0, g_on = -1;
    g_nframes = g_cap = 0, g_frame_ns = g_jobs = g_total_ns = 0;
    memset(g_ring_frame, 0, sizeof g_ring_frame);
}
