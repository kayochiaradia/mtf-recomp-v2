// The window's pacing: display slots (the late-frame rule) and low latency (the acquire's delay).
// doc: docs/dev/reference/frame-pipeline.md#pacing
//
// Slots: the console's display shows a present at the first 60 Hz vertical blank at or after its interval, so a frame
// late by a little takes the next blank and the picture before stays two periods (33 ms). late-frame = slot does that.
// On a PC the monitor's refresh is not the console's: at 120 Hz or more, or with a variable refresh, a late frame shown
// at once is on screen 18 to 24 ms later instead of 33 (plano-9 B1). late-frame = now (the default) shows it at once
// and keeps the phase: the next present's slot is still one period after the slot it missed, as the old project's
// pace() (nvn_api_obj.c:745 at cf470a7) and mkw-recomp's do. Late by a whole period or more, both start a new phase.
//
// Low latency (mkw-recomp's frame_jit.c at 97364a25, MIT; THIRD_PARTY_NOTICES.md): an acquire returns no earlier than
// the next slot minus what a frame needs, the 90th percentile of the last 32 frames' time from acquire to GPU done,
// plus a 4 ms margin. The game starts its frame later and that frame reaches the screen at the same slot, younger. A
// slow frame raises the percentile at once; nothing integrates, so nothing swings.
#include "nvn_pace.h"

#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "gfx_backend.h"
#include "nvn_api.h"

uint64_t nvn_pace_slot(NvnPace *p, uint64_t now, int interval, NvnLateRule rule) {
    if (!interval) return p->phase = now;
    uint64_t want = p->phase + (uint64_t)interval * NVN_PERIOD_NS;
    if (!p->phase || now >= want + NVN_PERIOD_NS) {   // the first present, or a period late: a new phase
        if (p->phase) p->phase_restarts++;
        return p->phase = now;
    }
    if (now <= want) return p->phase = want;
    p->late++;
    if (rule == NVN_LATE_SLOT) return p->phase = want + NVN_PERIOD_NS;
    p->phase = want;   // NVN_LATE_NOW: shown at once; the next slot is still one period after the one it missed
    return now;
}

NvnLateRule nvn_pace_rule(void) {
    static int rule = -1;
    int r = __atomic_load_n(&rule, __ATOMIC_RELAXED);
    if (r < 0) {
        const char *v = cfg_str("late-frame");
        r = !strcmp(v, "slot") ? NVN_LATE_SLOT : NVN_LATE_NOW;
        if (strcmp(v, "slot") && strcmp(v, "now"))
            rt_say("nvn: late-frame \"%s\" is not now or slot: now is used", v);
        rt_log("nvn: late-frame %s: a frame late by less than a period %s", r == NVN_LATE_SLOT ? "slot" : "now",
               r == NVN_LATE_SLOT ? "takes the next slot (the console's rule)" : "is shown at once, the phase kept");
        __atomic_store_n(&rule, r, __ATOMIC_RELAXED);
    }
    return (NvnLateRule)r;
}

// ---- low latency
void nvn_jit_present(NvnJit *j, uint64_t slot, uint64_t acquired) {
    if (!acquired || !slot) return;
    plat_mutex_lock(&j->lock);
    unsigned i = j->npend++ % NVN_JIT_PENDING;
    j->pend[i].slot = slot, j->pend[i].acquired = acquired;
    plat_mutex_unlock(&j->lock);
}

void nvn_jit_done(NvnJit *j, uint64_t slot, uint64_t done) {
    plat_mutex_lock(&j->lock);
    for (unsigned i = 0; i < NVN_JIT_PENDING; i++)
        if (j->pend[i].slot == slot && j->pend[i].acquired) {
            int64_t w = (int64_t)(done - j->pend[i].acquired);   // acquire to GPU done
            if (w > 0) j->work[j->nwork++ % NVN_JIT_WORKS] = w;
            j->pend[i].acquired = 0;
            break;
        }
    int late = done > slot;
    j->late += late, j->frames++, j->late_all += late, j->frames_all++;
    plat_mutex_unlock(&j->lock);
}

static int cmp_i64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

static int64_t budget_locked(const NvnJit *j) {
    if (j->nwork < NVN_JIT_WORKS) return 0;
    int64_t v[NVN_JIT_WORKS];
    memcpy(v, j->work, sizeof v);
    qsort(v, NVN_JIT_WORKS, sizeof v[0], cmp_i64);
    return v[NVN_JIT_WORKS * 9 / 10] + NVN_JIT_MARGIN_NS;
}

int64_t nvn_jit_budget(NvnJit *j) {
    plat_mutex_lock(&j->lock);
    int64_t b = budget_locked(j);
    plat_mutex_unlock(&j->lock);
    return b;
}

uint64_t nvn_jit_start(NvnJit *j, uint64_t next_slot) {
    if (!next_slot) return 0;
    plat_mutex_lock(&j->lock);
    int64_t b = budget_locked(j);
    uint64_t now = nvn_now_ns();
    if (!j->log_at) j->log_at = now;
    if (now - j->log_at >= 30000000000ull) {
        rt_log("nvn: low latency: an acquire waits until the slot minus %.1f ms (frame work p90 + margin); %u of %u "
               "frames done after their slot", b / 1e6, j->late, j->frames);
        j->log_at = now, j->late = j->frames = 0;
    }
    plat_mutex_unlock(&j->lock);
    return b && next_slot > (uint64_t)b ? next_slot - (uint64_t)b : 0;
}

int nvn_jit_on(void) { return !strcmp(cfg_str("low-latency"), "on"); }

static NvnJit g_jit;
NvnJit *nvn_jit(void) { return &g_jit; }

void gfx_frame_done(uint64_t display_ns, uint64_t done_ns) {
    if (display_ns) nvn_jit_done(&g_jit, display_ns, done_ns);
}

void nvn_jit_report(const char *when) {
    plat_mutex_lock(&g_jit.lock);
    int64_t b = budget_locked(&g_jit);
    rt_log("nvn: low latency %s%s: frame work p90 + margin %.1f ms; %llu of %llu frames done after their slot", when,
           nvn_jit_on() ? "" : " (off: measured only)", b / 1e6, (unsigned long long)g_jit.late_all,
           (unsigned long long)g_jit.frames_all);
    plat_mutex_unlock(&g_jit.lock);
}
