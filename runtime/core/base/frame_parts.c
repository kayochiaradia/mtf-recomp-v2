// Where a frame's time went (see frame_parts.h). doc: docs/dev/reference/perf-monitor.md#the-frames-parts
#include "frame_parts.h"

#include <string.h>

#include "platform/platform.h"

typedef struct {
    uint64_t ns[FRAME_PARTS], waits;   // since the thread started; waits: every wait, what a renderer call leaves out
    uint64_t last[FRAME_PARTS];        // at its last present
    uint32_t epoch;                    // the showing that present belongs to
    int presents;                      // it made the last present: its waits are its own frame's
} Thread;

static _Thread_local Thread t;
static int g_on;
static uint32_t g_epoch;                     // one more each time the monitor asks again
static uint64_t g_shared[FRAME_PARTS], g_replay[REPLAY_PARTS];                // atomic totals
static uint64_t g_shared_last[FRAME_PARTS], g_replay_last[REPLAY_PARTS];      // the presenting thread's

static uint64_t load(const uint64_t *v) { return __atomic_load_n(v, __ATOMIC_RELAXED); }
static int on(void) { return __atomic_load_n(&g_on, __ATOMIC_RELAXED); }

void frame_parts_enable(int want) {
    if (want && !on()) __atomic_add_fetch(&g_epoch, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_on, want != 0, __ATOMIC_RELEASE);
}

uint64_t frame_parts_clock(void) { return on() ? plat_now_ns() : 0; }

static void add(int part, uint64_t ns) { t.ns[part] += ns, t.waits += ns; }

void frame_parts_wait(int part, uint64_t since) {
    if (since) add(part, plat_now_ns() - since);
}

void frame_parts_wait_shared(int part, uint64_t ns) {
    if (!on()) return;
    if (t.presents) add(part, ns);
    else __atomic_add_fetch(&g_shared[part], ns, __ATOMIC_RELAXED);
}

// The start less the waits so far: the end less the waits by then is the renderer's own time.
uint64_t frame_parts_enter(void) {
    uint64_t now = frame_parts_clock();
    return now ? now - t.waits : 0;
}

void frame_parts_leave(uint64_t entered) {
    if (entered) t.ns[FRAME_RENDERER] += plat_now_ns() - t.waits - entered;
}

void frame_parts_replay(int kind, uint64_t ns) {
    if (on()) __atomic_add_fetch(&g_replay[kind], ns, __ATOMIC_RELAXED);
}
uint64_t frame_parts_replay_total(int kind) { return load(&g_replay[kind]); }

static uint32_t us(double ns) { return ns <= 0 ? 0 : ns >= 4e12 ? 4000000000u : (uint32_t)(ns / 1e3 + 0.5); }

void frame_parts_split(uint64_t gap_ns, const uint64_t own[FRAME_PARTS], const uint64_t shared[FRAME_PARTS],
                       uint64_t work, uint64_t slot, FrameParts *out) {
    double gap = (double)gap_ns, part[FRAME_PARTS] = {0}, sum = 0;
    for (int i = FRAME_GAME + 1; i < FRAME_PARTS; i++) sum += part[i] = (double)own[i];
    if (sum > gap) {
        for (int i = FRAME_GAME + 1; i < FRAME_PARTS; i++) part[i] *= gap / sum;
        sum = gap;
    }
    part[FRAME_GAME] = gap - sum;
    static const int NAMED[] = {FRAME_WAIT_RENDER, FRAME_WAIT_GPU, FRAME_PACING};
    for (unsigned k = 0; k < sizeof NAMED / sizeof *NAMED; k++) {
        double take = (double)shared[NAMED[k]], left = part[FRAME_WAIT_THREADS];
        take = take < left ? take : left;
        part[NAMED[k]] += take, part[FRAME_WAIT_THREADS] -= take;
    }
    for (int i = 0; i < FRAME_PARTS; i++) out->part_us[i] = us(part[i]);
    double w = (double)work, s = (double)(slot < work ? slot : work);
    if (w > gap) s *= gap / w, w = gap;   // a job that began before the frame did
    out->replay_us[REPLAY_WORK] = us(w - s), out->replay_us[REPLAY_SLOT] = us(s), out->replay_us[REPLAY_IDLE] = us(gap - w);
}

int frame_parts_present(uint64_t gap_ns, FrameParts *out) {
    memset(out, 0, sizeof *out);
    if (!on()) return 0;
    uint32_t epoch = __atomic_load_n(&g_epoch, __ATOMIC_ACQUIRE);
    int known = t.presents && t.epoch == epoch && gap_ns;
    uint64_t own[FRAME_PARTS], shared[FRAME_PARTS], replay[REPLAY_PARTS];
    for (int i = 0; i < FRAME_PARTS; i++) {
        uint64_t all = load(&g_shared[i]);
        own[i] = t.ns[i] - t.last[i], t.last[i] = t.ns[i];
        shared[i] = all - g_shared_last[i], g_shared_last[i] = all;
    }
    for (int i = 0; i < REPLAY_PARTS; i++) {
        uint64_t all = load(&g_replay[i]);
        replay[i] = all - g_replay_last[i], g_replay_last[i] = all;
    }
    t.presents = 1, t.epoch = epoch;
    if (known) frame_parts_split(gap_ns, own, shared, replay[REPLAY_WORK], replay[REPLAY_SLOT], out);
    return known;
}
