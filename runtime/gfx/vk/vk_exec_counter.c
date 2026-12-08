// Samples-passed counts and render conditions of a replayed submission.
// doc: docs/dev/reference/vk-backend.md#counters-and-render-conditions
//
// Ported from the owner's earlier project (MarioTennisFeverRecomp, runtime/vk_exec_xfer.c @ cf470a7, MIT:
// THIRD_PARTY_NOTICES.md), reorganised: the parts decided without a GPU (the pending reports, the condition, the
// running count, when draws are counted) are functions of their own for the self-test, and a segment of queries
// reaches the completion thread as one of the job's posts (VKP_SAMPLES), in order with its other reports.
//
// Samples passed (NVN_COUNTER_TYPE_SAMPLES_PASSED) is a running count on the queue: ResetCounter zeroes it, every draw
// after it adds the samples that passed the depth and stencil tests, ReportCounter writes the running value. Here it
// is counted with Vulkan occlusion queries: after a reset the first draw of a pass begins one (precise where the device
// has occlusionQueryPrecise); it ends with the pass, or at the next report or reset, and the next draw begins another.
// A game resets, draws the objects it tests, reports: so counting stops at a report and starts again at the next
// reset. Once the game reports twice without a reset between them, every draw is counted from then on. The queries
// closed since the last report or reset form a segment: the completion thread reads their results once the job is
// done, adds them to the running count (a reset zeroes it) and writes a report's count. A draw the replay leaves out
// for a reason of its own while counting (a refused pipeline, a full ring) makes the count at least 1: the object
// it tests stays visible. Query slots come from one ring that the completion thread resets from the host.
//
// SetRenderEnableConditional is decided here, on the replay thread, from the game's memory: NVN compares the counters
// at addr and addr + 16 (VK_EXT_conditional_rendering compares one 32-bit word with zero). A report not done yet
// (recorded earlier in this job or in one the GPU has not finished) reads as 0 when it is a timestamp's (their counter
// word is 0) and as unknown when it is a samples-passed count; an unknown or unreadable condition renders, which
// costs at most the work the condition would have saved.
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "nvn/nvn.h"
#include "vk_exec.h"

// ---- reports not done yet, by address (any thread may ask; the replay thread adds)
// A game reports hundreds of counters a frame and conditions on them later in the same submission: every one has to
// be found, or the condition reads an older count from memory (the old project's missing courts and blinking shadows).
#define PENDING_BITS 16
#define PENDING_N (1u << PENDING_BITS)
#define PENDING_PROBES 256u
static struct { uint64_t addr, seq; int unknown; } g_pending[PENDING_N];
static uint64_t g_pending_lost;   // the newest job of a report that found no slot: until it is done a miss is unknown

static unsigned pending_home(uint64_t addr) {
    return (unsigned)(((addr >> 3) * 0x9E3779B97F4A7C15ull) >> (64 - PENDING_BITS));
}

void vk_counter_pending_add(uint64_t addr, uint64_t seq, int unknown, uint64_t done) {
    unsigned i = pending_home(addr), slot = PENDING_N;
    for (unsigned n = 0; n < PENDING_PROBES; n++, i = (i + 1) & (PENDING_N - 1)) {
        if (g_pending[i].addr == addr) {
            slot = i;
            break;
        }
        if (slot == PENDING_N && g_pending[i].seq <= done) slot = i;   // free, or its report is done
        if (!g_pending[i].addr) break;                                  // the end of this address's run
    }
    if (slot == PENDING_N) {   // PENDING_PROBES live reports in a row: a miss is unknown, which renders
        g_pending_lost = seq;
        return;
    }
    g_pending[slot].addr = addr, g_pending[slot].seq = seq, g_pending[slot].unknown = unknown;
}

int vk_counter_pending_find(uint64_t addr, uint64_t done, int *unknown) {
    unsigned i = pending_home(addr);
    for (unsigned n = 0; n < PENDING_PROBES && g_pending[i].addr; n++, i = (i + 1) & (PENDING_N - 1))
        if (g_pending[i].addr == addr) {
            if (g_pending[i].seq <= done) break;
            *unknown = g_pending[i].unknown;
            return 1;
        }
    *unknown = 1;
    return g_pending_lost > done;
}

void vk_counter_pending_clear(void) { memset(g_pending, 0, sizeof g_pending), g_pending_lost = 0; }

// ---- the condition
int vk_counter_decide(int mode, int rx, uint64_t x, int ry, uint64_t y) {
    if (rx != VK_WORD_READ || ry != VK_WORD_READ) return 1;   // unreadable or unknown: rendered
    return mode == VK_COND_RENDER_IF_EQUAL ? x == y : x != y;
}

// ---- the running count (completion thread)
uint64_t vk_counter_sum(const uint64_t *pairs, uint32_t n, uint32_t *unavailable) {
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (pairs[2 * i + 1]) sum += pairs[2 * i];
        else sum += 1, ++*unavailable;   // done with its job and still unavailable: it will not be; counted as seen
    }
    return sum;
}

uint64_t vk_counter_next(uint64_t count, uint64_t sum, int reset, int lost) {
    if (reset) return 0;
    count += sum;
    return lost && !count ? 1 : count;
}

// ---- when draws are counted (replay thread)
void vk_counter_on_reset(VkOccState *s) { s->counting = 1, s->reported = 0; }

int vk_counter_on_report(VkOccState *s) {
    int now_keep = s->reported && !s->keep;
    if (now_keep) s->keep = 1;
    s->reported = 1;
    s->counting = s->keep;   // a report ends counting, unless every draw is counted from now on
    return now_keep;
}

// ---- occlusion queries
#define OQ_N 4096
typedef struct { int reset, lost; uint32_t n; uint32_t q[]; } Segment;

static VkQueryPool g_qp;
static int g_ready;                      // 0 not made yet, 1 counting, -1 not counted (option off, or no pool)
static VkQueryControlFlags g_flags;
static volatile uint8_t g_busy[OQ_N];    // from its begin until the completion thread read and reset the slot
static uint32_t g_next;                  // replay: the ring's next slot
static VkOccState g_occ;                 // replay
static int g_open = -1;                  // replay: the slot whose query is active in the open pass
static uint32_t *g_seg, g_nseg, g_capseg;   // replay: slots closed since the last report or reset
static int g_lost;                       // replay: the segment missed a draw
static uint64_t g_count;                 // completion thread: samples since the last reset
static uint64_t g_queries, g_reports, g_resets, g_lost_segments, g_ring_full, g_unavailable;
static uint64_t g_cond[4];               // conditions: drawn, not drawn, unknown (drawn), unreadable (drawn)

int vk_counter_on(void) {
    if (g_ready) return g_ready > 0;
    g_ready = -1;
    if (!cfg_int("vk-occlusion")) {
        rt_log("vk counter: --vk-occlusion 0: samples-passed reports write 0 and render conditions are not evaluated");
        return 0;
    }
    VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_OCCLUSION, OQ_N, 0};
    VkResult r = vkCreateQueryPool(g_vk.dev, &qi, NULL, &g_qp);
    if (r != VK_SUCCESS) {
        rt_log("vk counter: no occlusion query pool (%s): samples-passed reports write 0", vk_result_name(r));
        return 0;
    }
    vkResetQueryPool(g_vk.dev, g_qp, 0, OQ_N);   // host-query-reset: a required row (vk-caps.md)
    g_flags = g_vk.caps.occlusion_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0;
    g_ready = 1;
    return 1;
}

static void close_query(VkRec *r) {
    if (g_open < 0) return;
    vkCmdEndQuery(r->cb, g_qp, (uint32_t)g_open);
    if (g_nseg == g_capseg) {
        g_capseg = g_capseg ? g_capseg * 2 : 64;
        g_seg = realloc(g_seg, sizeof *g_seg * g_capseg);
        if (!g_seg) rt_fatal("vk counter: out of memory");
    }
    g_seg[g_nseg++] = (uint32_t)g_open;
    g_open = -1;
}

void vk_counter_pass_end(VkRec *r) { close_query(r); }

void vk_counter_dropped(void) {
    if (g_occ.counting) g_lost = 1;
}

void vk_counter_draw(VkRec *r) {
    if (!g_occ.counting || g_open >= 0 || g_ready <= 0) return;
    uint32_t q = g_next % OQ_N;
    if (__atomic_load_n(&g_busy[q], __ATOMIC_ACQUIRE)) {
        if (!g_ring_full++) rt_log("vk counter: the occlusion query ring is full: draws left uncounted (seen)");
        g_lost = 1;
        return;
    }
    g_busy[q] = 1, g_next++, g_queries++;
    vkCmdBeginQuery(r->cb, g_qp, q, g_flags);
    g_open = (int)q;
}

// Hands the segment to the completion thread with a report (addr) or a reset (addr 0).
static void segment(VkRec *r, uint64_t addr, int reset) {
    close_query(r);
    Segment *s = malloc(sizeof *s + sizeof *s->q * g_nseg);
    if (!s) rt_fatal("vk counter: out of memory");
    s->reset = reset, s->lost = g_lost, s->n = g_nseg;
    memcpy(s->q, g_seg, sizeof *s->q * g_nseg);
    g_lost_segments += g_lost && !reset;
    g_nseg = 0, g_lost = 0;
    vk_job_post(r->job, VKP_SAMPLES, addr, 16, (uint64_t)(uintptr_t)s);
}

void vk_counter_reset(VkRec *r, int counter) {
    if (counter != NVN_COUNTER_TYPE_SAMPLES_PASSED || !vk_counter_on()) return;
    segment(r, 0, 1);
    vk_counter_on_reset(&g_occ);
    g_resets++;
}

void vk_counter_report(VkRec *r, int counter, uint64_t addr) {
    int samples = counter == NVN_COUNTER_TYPE_SAMPLES_PASSED && vk_counter_on();
    if (samples) {
        segment(r, addr, 0);
        if (vk_counter_on_report(&g_occ))
            rt_log("vk counter: samples passed reported twice without a reset: every draw counted from now on");
        g_reports++;
    } else {   // NVNcounterData {0, the clock}: the counters other than samples passed are not measured
        if (counter != NVN_COUNTER_TYPE_TIMESTAMP && counter != NVN_COUNTER_TYPE_TIMESTAMP_TOP)
            vk_exec_once("counter", "vk exec: counter %d is reported as 0 (timestamps and samples passed are "
                         "measured)", counter);
        vk_job_post(r->job, VKP_TIMESTAMP, addr, 16, 0);
    }
    if (g_ready > 0) vk_counter_pending_add(addr, r->job->seq, samples, vk_sync_completed());
}

// The completion thread, in the job's order of posts: a segment's results into the running count.
void vk_counter_post(const VkPost *p) {
    Segment *s = (Segment *)(uintptr_t)p->value;
    uint64_t sum = 0, v[64 * 2];
    for (uint32_t i = 0; i < s->n;) {
        uint32_t j = i + 1;
        while (j < s->n && j - i < 64 && s->q[j] == s->q[j - 1] + 1) j++;
        VkResult r = vkGetQueryPoolResults(g_vk.dev, g_qp, s->q[i], j - i, sizeof v, v, 2 * sizeof v[0],
                                           VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (r != VK_SUCCESS && r != VK_NOT_READY) vk_die(r, "vkGetQueryPoolResults", __FILE__, __LINE__);
        vkResetQueryPool(g_vk.dev, g_qp, s->q[i], j - i);
        uint32_t before = (uint32_t)g_unavailable, un = 0;
        sum += vk_counter_sum(v, j - i, &un);
        g_unavailable += un;
        if (!before && un) rt_log("vk counter: a query not available after its job: counted as seen");
        for (uint32_t k = i; k < j; k++) __atomic_store_n(&g_busy[s->q[k]], 0, __ATOMIC_RELEASE);
        i = j;
    }
    g_count = vk_counter_next(g_count, sum, s->reset, s->lost);
    uint64_t avail;
    uint8_t *m = p->gpu && !s->reset ? gfx_gpu_to_host(p->gpu, &avail) : NULL;
    if (m && avail >= 16) {
        uint64_t d[2] = {g_count, gfx_now_ns()};
        memcpy(m, d, 16);
    }
    free(s);
}

// ---- SetRenderEnableConditional (replay thread)
static int counter_word(uint64_t addr, uint64_t *v) {
    int unknown;
    if (vk_counter_pending_find(addr, vk_sync_completed(), &unknown)) return *v = 0, unknown ? VK_WORD_UNKNOWN : VK_WORD_READ;
    uint64_t avail;
    const uint8_t *m = gfx_gpu_to_host(addr, &avail);
    if (!m || avail < 8) return VK_WORD_UNREADABLE;
    memcpy(v, m, 8);
    return VK_WORD_READ;
}

int vk_counter_condition(int mode, uint64_t addr) {
    if (!vk_counter_on()) return 1;
    uint64_t x = 0, y = 0;
    int rx = counter_word(addr, &x), ry = counter_word(addr + 16, &y);
    int on = vk_counter_decide(mode, rx, x, ry, y);
    if (rx == VK_WORD_UNREADABLE || ry == VK_WORD_UNREADABLE) g_cond[3]++;
    else if (rx == VK_WORD_UNKNOWN || ry == VK_WORD_UNKNOWN) g_cond[2]++;
    else g_cond[on ? 0 : 1]++;
    vk_trace_log("SetRenderEnableConditional mode %d at GPU %#llx: %llu, %llu (%s): %s", mode,
                 (unsigned long long)addr, (unsigned long long)x, (unsigned long long)y,
                 rx == VK_WORD_READ && ry == VK_WORD_READ ? "read" : "not known", on ? "drawn" : "not drawn");
    return on;
}

void vk_counter_stats_log(void) {
    if (g_ready <= 0) return;
    rt_log("vk counter: %llu samples-passed reports and %llu resets, %llu occlusion queries (%llu segments counted as "
           "seen for a draw left out, ring full %llu times, %llu queries unavailable)", (unsigned long long)g_reports,
           (unsigned long long)g_resets, (unsigned long long)g_queries, (unsigned long long)g_lost_segments,
           (unsigned long long)g_ring_full, (unsigned long long)g_unavailable);
    rt_log("vk counter: render conditions: %llu drawn, %llu not drawn, %llu drawn as not known yet, %llu drawn as "
           "unreadable", (unsigned long long)g_cond[0], (unsigned long long)g_cond[1], (unsigned long long)g_cond[2],
           (unsigned long long)g_cond[3]);
}

void vk_counter_destroy(void) {
    if (g_qp) vkDestroyQueryPool(g_vk.dev, g_qp, NULL);
    g_qp = VK_NULL_HANDLE, g_ready = 0, g_open = -1, g_nseg = 0, g_lost = 0, g_occ = (VkOccState){0};
    free(g_seg), g_seg = NULL, g_capseg = 0;
    memset((void *)g_busy, 0, sizeof g_busy);
    vk_counter_pending_clear();
}
