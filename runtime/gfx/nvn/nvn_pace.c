// The window's pacing: the display slots of its presents. doc: docs/dev/reference/frame-pipeline.md#pacing
//
// fixed (the console's rule): the display shows a present at the first 60 Hz vertical blank at or after its interval,
// so a frame late by a little takes the next blank and the picture before stays two periods (33 ms). The blanks are a
// clock of their own: its phase is wherever the first present put it. A "show it at once, keep the phase" rule
// (late-frame = now, as the old project's pace() and mkw-recomp's do) was measured and removed, it showed frames off
// the 60 Hz grid far more often (docs/research/present-modes.md).
//
// follow (plano-17 M1): this game paces itself (its main thread sleeps every frame to its own 60 Hz clock), so the
// slot clock is a second 60 Hz clock whose distance to the game's is chance: a finished picture waited for its slot a
// median 12.3 ms, anywhere from 0.2 to 20.8 ms in one run. follow moves the phase, not the rule: each present on time
// moves its slot 1/8 of the way toward "present + what a picture needs" (at most 0.25 ms, so the pictures stay evenly
// spaced), and a late present is shown that target after it and becomes the phase, where the console's rule would
// hold the picture before for 33 ms. A present whose texture the game had to wait for is paced by these slots, not by
// the game's clock: its slot stays on the grid, or following it would run the game faster than 60 Hz.
#include "nvn_pace.h"
#include "nvn_front.h"

#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/cfg_table.h"
#include "base/log.h"

static uint64_t period(const NvnPace *p) { return p->period ? p->period : NVN_PERIOD_NS; }

uint64_t nvn_pace_slot(NvnPace *p, uint64_t now, int interval) {
    if (!interval) return p->phase = now;
    uint64_t want = p->phase + (uint64_t)interval * period(p);
    if (!p->phase || now >= want + period(p)) {   // the first present, or a period late: a new phase
        if (p->phase) p->phase_restarts++;
        return p->phase = now;
    }
    if (now <= want) return p->phase = want;
    p->late++;
    return p->phase = want + period(p);
}

uint64_t nvn_pace_target(uint64_t cost_ns) {
    if (!cost_ns) return NVN_FOLLOW_MAX_NS;
    uint64_t t = cost_ns + NVN_FOLLOW_MARGIN_NS;
    return t < NVN_FOLLOW_MIN_NS ? NVN_FOLLOW_MIN_NS : t > NVN_FOLLOW_MAX_NS ? NVN_FOLLOW_MAX_NS : t;
}

// doc: docs/dev/reference/frame-pipeline.md#pacing
uint64_t nvn_pace_follow(NvnPace *p, uint64_t now, int interval, uint64_t target, int acquire_waited) {
    if (!interval) return p->phase = now;
    if (!p->phase) return p->phase = now + target;
    uint64_t want = p->phase + (uint64_t)interval * period(p);
    if (now > want) {   // late: a target after the present, the phase from now on (no picture held two periods)
        if (now >= want + period(p)) p->phase_restarts++;
        else p->late++;
        return p->phase = now + target;
    }
    if (acquire_waited) {
        p->held++;
        return p->phase = want;
    }
    int64_t move = ((int64_t)(want - now) - (int64_t)target) / NVN_FOLLOW_GAIN;   // > 0: earlier
    if (move > NVN_FOLLOW_STEP_NS) move = NVN_FOLLOW_STEP_NS;
    if (move < -NVN_FOLLOW_STEP_NS) move = -NVN_FOLLOW_STEP_NS;
    if (move > 0) p->moved_earlier++;
    else if (move < 0) p->moved_later++;
    p->moved_ns -= move;
    return p->phase = (uint64_t)((int64_t)want - move);
}

// doc: docs/dev/reference/frame-pipeline.md#pacing-after-steps-without-a-picture
uint64_t nvn_pace_after_skip(NvnPace *p, uint64_t now, int interval, uint64_t target) {
    p->after_skip++;
    if (!interval) return p->phase = now;
    if (!p->phase) return p->phase = now + target;
    uint64_t want = p->phase + (uint64_t)interval * period(p);
    if (now <= want) return p->phase = want;
    if (now >= want + period(p)) p->phase_restarts++;
    else p->late++;
    return p->phase = now + target;
}

// ---- the setting: the module's copy, set by its applier (any thread: the menu's, the settings file's)
static int g_mode = -1;   // atomic: NvnSlotPhase; -1 before nvn_pace_settings

const char *nvn_pace_mode_name(NvnSlotPhase m) { return m == NVN_SLOT_FOLLOW ? "follow" : "fixed"; }

static int word(const char *v) {
    return v && !strcmp(v, "follow") ? NVN_SLOT_FOLLOW : v && !strcmp(v, "fixed") ? NVN_SLOT_FIXED : -1;
}

// A value of the setting; another word (the command line takes any string) warns and is read as the table's default.
static int parse(const char *v) {
    int m = word(v);
    if (m >= 0) return m;
    const char *def = "fixed";
    for (int i = 0; i < CFG_TABLE.noptions; i++)
        if (!strcmp(CFG_TABLE.options[i].key, "slot-phase")) def = CFG_TABLE.options[i].def;
    rt_say("nvn: slot-phase \"%s\" is not follow or fixed: %s (the default) is used", v ? v : "", def);
    return word(def) < 0 ? NVN_SLOT_FIXED : word(def);
}

static void on_mode(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int m = parse(value);
    if (__atomic_exchange_n(&g_mode, m, __ATOMIC_RELAXED) == m) return;
    rt_log("nvn: slot-phase %s: %s", nvn_pace_mode_name((NvnSlotPhase)m),
           m == NVN_SLOT_FOLLOW ? "the 60 Hz slots slide toward the game's present plus what a picture needs"
                                : "the 60 Hz slots keep the first present's phase (the console's clock)");
}

NvnSlotPhase nvn_pace_mode(void) {
    int m = __atomic_load_n(&g_mode, __ATOMIC_RELAXED);
    if (m < 0) {   // no applier registered yet (a self-test of its own): the run's value, read once
        m = parse(cfg_str("slot-phase"));
        __atomic_store_n(&g_mode, m, __ATOMIC_RELAXED);
    }
    return (NvnSlotPhase)m;
}

void nvn_pace_settings(void) {
    cfg_watch("slot-phase", on_mode, NULL);
    __atomic_store_n(&g_mode, parse(cfg_str("slot-phase")), __ATOMIC_RELAXED);
}
