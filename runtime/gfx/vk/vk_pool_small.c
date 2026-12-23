// --vk-frame-overlap: the few small results a job writes into the game's memory (the picture's mean brightness, the
// lights' visibility). Written there by the GPU itself they would keep the game from its next picture until the GPU is
// done. A 4 KiB page that has only seen such writes for a while gets a copy of ours on the GPU: every GPU access inside
// it uses the copy, what the CPU changed goes up before each submission, and what the job wrote comes back when it is
// done. The game may then read a result one picture later than it would have. Guest pages are never protected: closing
// one the driver imported lost the GPU (RTX 5080, NVIDIA 621.47, 2026-12-22, gfx-vk-replay-pools-lazy).
// doc: docs/dev/reference/vk-backend.md#frame-overlap
#include <stdlib.h>
#include <string.h>

#include "vk_pool_int.h"

enum { PAGE = 4096, WORDS = PAGE / 4, SLOTS = 32, RANGES = 64 };
enum { STEADY = 30 };   // jobs that wrote a page, small writes only, before it gets its copy; doubled at each failure
enum { PAUSE = 64 };    // a result not written for this many jobs is waited for: a new scene's first is not the old one

typedef struct {
    uint8_t *page;            // NULL: free
    int on, fill;             // the copy is in use; and is still to be filled whole
    unsigned writes, failed;
    uint64_t last;            // the last job that wrote it
    uint32_t seen[WORDS];     // the page as the copy has it, but for results still to come back
    uint64_t up[WORDS];       // the job each word last went up for: an older job's result no longer replaces it
} Small;

static Small *g_small;        // SLOTS of them, under g_pool_lock
static VkBuf g_buf;           // slot i's copy at i * PAGE: a page's own alignment stays
static uint64_t g_job;        // the job being recorded (replay thread)
static struct { uint8_t *host; uint32_t n; } g_range[RANGES];   // what it wrote into copies
static unsigned g_nrange;
static uint64_t g_made, g_failed, g_back, g_ups, g_last_back;

static Small *find(const uint8_t *host) {
    uint8_t *page = (uint8_t *)((uintptr_t)host & ~(uintptr_t)(PAGE - 1));
    for (int i = 0; g_small && i < SLOTS; i++)
        if (g_small[i].page == page) return &g_small[i];
    return NULL;
}

static int inside(const uint8_t *host, uint64_t n) { return n && ((uintptr_t)host & (PAGE - 1)) + n <= PAGE; }

// g_pool_lock held. An access of [host, host + n) goes to its page's copy. 0: the page has none.
int vk_pool_small_use(const uint8_t *host, uint64_t n, VkSpan *out) {
    Small *s = inside(host, n) ? find(host) : NULL;
    if (!s || !s->on) return 0;
    uint64_t at = (uintptr_t)host & (PAGE - 1);
    out->buf = g_buf.buf, out->off = (VkDeviceSize)(s - g_small) * PAGE + at, out->avail = PAGE - at;
    return 1;
}

static void fail(Small *s) {   // back to the game's own memory, and longer until the next try
    g_failed += s->on != 0;
    s->on = 0, s->writes = 0, s->failed += s->failed < 10;
}

// g_pool_lock held. The GPU uses these bytes in place. More than one page's copy could serve: that page never gets one,
// or loses it.
void vk_pool_small_mixed(const uint8_t *host, uint64_t n) {
    if (inside(host, n)) return;
    for (int i = 0; g_small && i < SLOTS; i++)
        if (g_small[i].page && g_small[i].page < host + n && g_small[i].page + PAGE > host) fail(&g_small[i]);
}

// g_pool_lock held. The job being recorded writes [host, host + n). Not WHY_NONE: the game must wait for this one.
VkHoldWhy vk_pool_small_wrote(uint8_t *host, uint64_t n) {
    if (!inside(host, n)) {
        vk_pool_small_mixed(host, n);
        return WHY_WIDE;
    }
    Small *s = find(host);
    for (int i = 0; !s && i < SLOTS && g_small; i++)
        if (!g_small[i].page) s = &g_small[i], memset(s, 0, sizeof *s), s->page = host - ((uintptr_t)host & (PAGE - 1));
    if (!s) return WHY_FULL;
    VkHoldWhy late = s->last + PAUSE < g_job ? WHY_LATE : WHY_NONE;
    if (s->last != g_job) s->writes++, s->last = g_job;
    if (!s->on) return WHY_NEW;
    for (unsigned i = 0; i < g_nrange; i++)
        if (g_range[i].host == host && g_range[i].n >= n) return late;
    if (g_nrange == RANGES) {   // its result would not come back: in place from here on
        fail(s);
        return WHY_FULL;
    }
    g_range[g_nrange].host = host, g_range[g_nrange++].n = (uint32_t)n;
    return late;
}

// A job's start (replay thread, no lock held): pages that have been steady get their copy. The jobs before wrote them in
// place, so those are waited for, once.
void vk_pool_small_begin(uint64_t job) {
    if (g_job == job) return;
    g_job = job, g_nrange = 0;
    plat_mutex_lock(&g_pool_lock);
    if (!g_small) g_small = calloc(SLOTS, sizeof *g_small);
    int ready = 0;
    for (int i = 0; g_small && i < SLOTS; i++)
        ready |= g_small[i].page && !g_small[i].on && g_small[i].writes >= (unsigned)STEADY << g_small[i].failed;
    plat_mutex_unlock(&g_pool_lock);
    if (!ready || (!g_buf.buf && !vk_buf_make(&g_buf, SLOTS * PAGE, VK_POOL_USAGE, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                             "small results"))) return;
    vk_sync_wait(job - 1, ~0ull);
    plat_mutex_lock(&g_pool_lock);
    for (int i = 0; i < SLOTS; i++) {
        Small *s = &g_small[i];
        if (!s->page || s->on || s->writes < (unsigned)STEADY << s->failed) continue;
        s->on = s->fill = 1, g_made++;
        memset(s->up, 0, sizeof s->up);
    }
    plat_mutex_unlock(&g_pool_lock);
}

static void barrier(VkCommandBuffer cb, VkAccessFlags2 from, VkPipelineStageFlags2 to_stage, VkAccessFlags2 to) {
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, from, to_stage, to};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 1, &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

// g_pool_lock held. The words the CPU changed since the copies last had them, before the submission that uses them.
void vk_pool_small_up(VkCommandBuffer cb, VkArena *arena) {
    int any = 0;
    for (int i = 0; g_small && i < SLOTS; i++) {
        Small *s = &g_small[i];
        if (!s->page || !s->on) continue;
        uint32_t now[WORDS];
        memcpy(now, s->page, PAGE);
        if (!s->fill && !memcmp(now, s->seen, PAGE)) continue;
        VkBuffer sb;
        VkDeviceSize so;
        memcpy(vk_arena_get(arena, PAGE, 16, &sb, &so), now, PAGE);
        VkBufferCopy c[WORDS / 2 + 1];
        uint32_t k = 0;
        for (uint32_t w = 0; w < WORDS;) {
            uint32_t from = w;
            for (; w < WORDS && (s->fill || now[w] != s->seen[w]); w++) s->up[w] = g_job;
            if (w > from) c[k++] = (VkBufferCopy){so + from * 4, (VkDeviceSize)i * PAGE + from * 4, (w - from) * 4};
            else w++;
        }
        memcpy(s->seen, now, PAGE);
        s->fill = 0;
        if (!any++) barrier(cb, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        vkCmdCopyBuffer(cb, sb, g_buf.buf, k, c);
        g_ups++;
    }
    if (any)
        barrier(cb, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
}

// The job's end (replay thread, outside a render pass): its results to staging; the completion thread hands them on.
void vk_pool_small_end(VkCommandBuffer cb, VkJob *j) {
    if (!g_nrange) return;
    barrier(cb, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    plat_mutex_lock(&g_pool_lock);
    for (unsigned i = 0; i < g_nrange; i++) {
        VkSpan s;
        VkBuffer sb;
        VkBufferCopy c = {0, 0, g_range[i].n};
        if (!vk_pool_small_use(g_range[i].host, g_range[i].n, &s)) continue;   // it failed since
        uint8_t *st = vk_arena_get(j->arena, g_range[i].n, 16, &sb, &c.dstOffset);
        c.srcOffset = s.off;
        vkCmdCopyBuffer(cb, s.buf, sb, 1, &c);
        vk_job_post(j, VKP_RESULT, (uint64_t)(uintptr_t)g_range[i].host, g_range[i].n, (uint64_t)(uintptr_t)st);
    }
    plat_mutex_unlock(&g_pool_lock);
    barrier(cb, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    g_nrange = 0;
}

// The completion thread: one result into the game's memory, but for the words the CPU wrote after the job.
void vk_pool_small_back(uint8_t *host, const uint8_t *from, uint32_t n, uint64_t job) {
    plat_mutex_lock(&g_pool_lock);
    Small *s = find(host);
    if (s && s->on) {
        uint32_t at = (uint32_t)((uintptr_t)host & (PAGE - 1));
        for (uint32_t k = 0; k < n;) {
            uint32_t w = (at + k) / 4, len = 4 - (at + k) % 4;
            if (len > n - k) len = n - k;
            uint8_t *seen = (uint8_t *)s->seen + at + k;
            if (s->up[w] <= job) {
                if (!memcmp(host + k, seen, len)) memcpy(host + k, from + k, len);
                memcpy(seen, from + k, len);
            }
            k += len;
        }
        g_back++;
    }
    plat_mutex_unlock(&g_pool_lock);
}

// g_pool_lock held; no job that uses them is left (vk_pool_gone waited).
void vk_pool_small_drop(const uint8_t *lo, const uint8_t *hi) {
    for (int i = 0; g_small && i < SLOTS; i++)
        if (g_small[i].page >= lo && g_small[i].page < hi) g_small[i].page = NULL, g_small[i].on = 0;
}

uint64_t vk_pool_small_results(void) { return g_last_back; }

void vk_pool_small_destroy(void) {
    g_last_back = g_back;
    if (g_made)
        rt_log("vk pool: small results: %llu pages got a copy on the GPU, %llu lost it again; %llu results came back, "
               "%llu times the CPU's changes went up", (unsigned long long)g_made, (unsigned long long)g_failed,
               (unsigned long long)g_back, (unsigned long long)g_ups);
    free(g_small), g_small = NULL;
    vk_buf_free(&g_buf);
    g_job = g_made = g_failed = g_back = g_ups = 0, g_nrange = 0;
}
