// The performance monitor's frame ring (see perf_frames.h). doc: docs/dev/reference/perf-monitor.md#the-frame-ring
//
// One writer, readers without a lock, as a sequence lock does it: before the writer fills the slot of frame i it
// announces i (g_claim), then fills the slot, then publishes it (g_head). A reader copies the published frames, then
// reads the announcement: any frame the writer may have been overwriting meanwhile (its slot taken by a newer frame)
// is dropped from the copy. Every word is read and written with atomic operations, so nothing is a data race.
#include "perf_frames.h"

#include <string.h>

enum { TIMES = 5, WORDS = TIMES + (sizeof(FrameParts) + 7) / 8 };
static uint64_t g_ring[PERF_FRAMES][WORDS];
static uint64_t g_head;      // frames published (the writer's next index)
static uint64_t g_claim;     // frames the writer has started (g_head, or g_head + 1 while it fills a slot)
static uint64_t g_since;     // g_head when the monitor was last shown
static int g_on;
static uint64_t g_recorded, g_hidden;   // the writer's own counts

// The writer's own counter: one writer, so a load and a store (no locked add on the present path).
static void count(uint64_t *c) { __atomic_store_n(c, __atomic_load_n(c, __ATOMIC_RELAXED) + 1, __ATOMIC_RELAXED); }

void perf_frames_enable(int on) {
    if (on && !__atomic_load_n(&g_on, __ATOMIC_ACQUIRE))
        __atomic_store_n(&g_since, __atomic_load_n(&g_head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    __atomic_store_n(&g_on, on ? 1 : 0, __ATOMIC_RELEASE);
}

int perf_frames_on(void) { return __atomic_load_n(&g_on, __ATOMIC_RELAXED); }

// doc: docs/dev/reference/perf-monitor.md#what-it-costs
void perf_frames_push(uint64_t frame, uint64_t at_ns, uint64_t gap_ns, uint64_t cpu_ns, uint64_t proc_ns,
                      const FrameParts *parts) {
    if (!__atomic_load_n(&g_on, __ATOMIC_RELAXED)) {   // hidden: this flag read is the whole cost
        count(&g_hidden);
        return;
    }
    uint64_t i = __atomic_load_n(&g_head, __ATOMIC_RELAXED);
    __atomic_store_n(&g_claim, i + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);   // the announcement before any word of the slot
    uint64_t *s = g_ring[i % PERF_FRAMES];
    uint64_t w[WORDS] = {frame, at_ns, gap_ns, cpu_ns, proc_ns};
    if (parts) memcpy(&w[TIMES], parts, sizeof *parts);
    for (int k = 0; k < WORDS; k++) __atomic_store_n(&s[k], w[k], __ATOMIC_RELAXED);
    __atomic_store_n(&g_head, i + 1, __ATOMIC_RELEASE);
    count(&g_recorded);
}

int perf_frames_copy(PerfFrame *out, int cap) {
    uint64_t head = __atomic_load_n(&g_head, __ATOMIC_ACQUIRE), since = __atomic_load_n(&g_since, __ATOMIC_ACQUIRE);
    uint64_t n = head > since ? head - since : 0;
    if (cap < 0) cap = 0;
    if (n > (uint64_t)cap) n = (uint64_t)cap;
    if (n > PERF_FRAMES) n = PERF_FRAMES;
    uint64_t first = head - n;
    for (uint64_t i = 0; i < n; i++) {
        const uint64_t *s = g_ring[(first + i) % PERF_FRAMES];
        uint64_t w[WORDS];
        for (int k = 0; k < WORDS; k++) w[k] = __atomic_load_n(&s[k], __ATOMIC_RELAXED);
        out[i] = (PerfFrame){w[0], w[1], w[2], w[3], w[4], {{0}, {0}}};
        memcpy(&out[i].parts, &w[TIMES], sizeof out[i].parts);
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);   // the slots' words before the announcement read below
    uint64_t claim = __atomic_load_n(&g_claim, __ATOMIC_RELAXED);
    uint64_t safe = claim > PERF_FRAMES ? claim - PERF_FRAMES : 0;   // older frames' slots may hold newer ones now
    if (first < safe) {
        uint64_t drop = safe - first < n ? safe - first : n;
        memmove(out, out + drop, (size_t)(n - drop) * sizeof *out);
        n -= drop;
    }
    return (int)n;
}

void perf_frames_counts(uint64_t *recorded, uint64_t *hidden) {
    *recorded = __atomic_load_n(&g_recorded, __ATOMIC_RELAXED);
    *hidden = __atomic_load_n(&g_hidden, __ATOMIC_RELAXED);
}

void perf_frames_reset(void) {
    __atomic_store_n(&g_on, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_head, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_claim, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_since, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_recorded, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_hidden, 0, __ATOMIC_RELAXED);
}
