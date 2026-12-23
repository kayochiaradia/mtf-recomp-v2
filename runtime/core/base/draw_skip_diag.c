// The diagnostic of steps without a picture, off unless one of its variables is set (the log says so then).
// doc: docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture
//
//   MTF_DIAG_DRAW_SKIP=N          force the pattern: a picture every N-th step only (N 2 to 4, the intervals the policy
//                                 of realtime uses), whatever the setting decides
//   MTF_DIAG_DRAW_SKIP_PHASE=N    the pattern counted from step N (which steps of the game's own even/odd work lose
//                                 their picture)
//   MTF_DIAG_DRAW_SKIP_FROM=N     the pattern, the cost, the forced interval and the flips from step N on (default 1)
//   MTF_DIAG_DRAW_COST_MS=X       every present sleeps X ms more: a PC that needs that much longer for each picture
//   MTF_DIAG_DRAW_COST_UNTIL=N    the made-up cost ends at step N (the PC is fast again: the policy comes back)
//   MTF_DIAG_DRAW_COST_OUTSIDE=1  the made-up cost only on steps outside the match (a heavy introduction or results
//                                 screen: the policy of the steps outside the match acts, the match's keeps its rate)
//   MTF_DIAG_HITCH=S:MS[:E],...   one present at step S or the first after it sleeps MS ms more, again every E steps
//                                 when E is given: a hitch (a single slow step), not a slower PC
//   MTF_DIAG_STEP_LOG=path        one row a step: step, host ns, picture, interval, the step clock's debt (us), the pad
//                                 states the step read (with --frame-link 1), the step's worth in 64ths of a 1/60 s
//                                 step (step_rate.c), the watched bytes (guest_watch.c), the game's presents before the
//                                 step, the step's rate, whether it is in the match and the game steps it begins
//   MTF_DIAG_PRESENT_INTERVAL=N   every present asks for N display periods, whatever the game asked
//   MTF_DIAG_SPEED_FLIP=N         from step _FROM, every N steps, game-speed turned to its other value through the
//                                 menu's own path (cfg_menu_set: saved, the watchers called), as a player would
//   MTF_DIAG_CAP_FLIP=N[:V]       the same for frame-rate-cap, between 60 and V (default 30; 120: the match's rate)
//   MTF_DIAG_SET=S:row=value,...  at step S, the row set to value through the menu's path (any row: GTAO, SMAA, the
//                                 upscaler and its quality, the window's size), each once, in step order
//
// Guest bytes watched or dumped: guest_watch.c; pad states recorded and given back: pad_trace.c.
//
// Environment variables, not rows of the settings table: the made-up cost sleeps inside the game's present and the
// forced pattern overrides the policy; neither is for a player.
#include "draw_skip_diag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_menu.h"
#include "base/guest_watch.h"
#include "base/log.h"
#include "base/pad_trace.h"
#include "base/step_rate.h"
#include "platform/platform.h"

enum { HITCHES = 16, SETS = 64 };
typedef struct {
    uint64_t step, every, ns;
} Hitch;
typedef struct {
    uint64_t step;
    char row[40], value[40];
} Set;

static int g_ready;   // atomic: 0 not read yet, 1 on, -1 off
static int g_pattern, g_interval = -1;
static char g_cap_to[16] = "30";   // MTF_DIAG_CAP_FLIP's other value
static uint64_t g_from = 1, g_cost_ns, g_cost_until = UINT64_MAX, g_flip, g_cap_flip, g_phase, g_presents;
static int g_cost_outside;
static FILE *g_log;
static Hitch g_hitch[HITCHES];
static int g_nhitch;
static Set g_set[SETS];
static int g_nset, g_set_at;

// S:MS[:E] items separated by ','; a malformed one ends the list (the log says so).
static void load_hitches(const char *v) {
    while (*v && g_nhitch < HITCHES) {
        char *end;
        Hitch h = {strtoull(v, &end, 10), 0, 0};
        double ms = *end == ':' ? strtod(end + 1, &end) : 0;
        if (*end == ':') h.every = strtoull(end + 1, &end, 10);
        if (!h.step || ms <= 0 || (*end && *end != ',')) {
            rt_say("draw-skip: MTF_DIAG_HITCH item %d is not step:ms[:every]; the items before it are used", g_nhitch + 1);
            return;
        }
        h.ns = (uint64_t)(ms * 1e6), g_hitch[g_nhitch++] = h;
        v = *end ? end + 1 : end;
    }
}

// S:row=value items separated by ','; kept in step order (a sort of at most 64).
static void load_sets(const char *v) {
    while (*v && g_nset < SETS) {
        Set s = {0};
        int at = 0;
        if (sscanf(v, "%llu:%39[^=,]=%39[^,]%n", (unsigned long long *)&s.step, s.row, s.value, &at) != 3 || !at ||
            (v[at] && v[at] != ',')) {
            rt_say("draw-skip: MTF_DIAG_SET item %d is not step:row=value; the items before it are used", g_nset + 1);
            break;
        }
        int i = g_nset++;
        for (; i > 0 && g_set[i - 1].step > s.step; i--) g_set[i] = g_set[i - 1];
        g_set[i] = s;
        v += at + (v[at] == ',');
    }
}

static void init(void) {
    const char *v;
    int any = 0;
    if ((v = getenv("MTF_DIAG_DRAW_SKIP")) && atoi(v) >= 2 && atoi(v) <= 4) g_pattern = atoi(v), any = 1;
    if ((v = getenv("MTF_DIAG_DRAW_SKIP_PHASE")) && atoi(v) > 0) g_phase = (uint64_t)atoi(v);
    if ((v = getenv("MTF_DIAG_DRAW_SKIP_FROM")) && atoll(v) > 0) g_from = (uint64_t)atoll(v);
    if ((v = getenv("MTF_DIAG_DRAW_COST_MS")) && atof(v) > 0) g_cost_ns = (uint64_t)(atof(v) * 1e6), any = 1;
    if ((v = getenv("MTF_DIAG_DRAW_COST_UNTIL")) && atoll(v) > 0) g_cost_until = (uint64_t)atoll(v);
    if ((v = getenv("MTF_DIAG_DRAW_COST_OUTSIDE")) && atoi(v) == 1) g_cost_outside = 1;
    if ((v = getenv("MTF_DIAG_HITCH")) && *v) load_hitches(v), any |= g_nhitch > 0;
    any |= guest_watch_init();
    if ((v = getenv("MTF_DIAG_PRESENT_INTERVAL")) && atoi(v) >= 0 && atoi(v) <= 5) g_interval = atoi(v), any = 1;
    if ((v = getenv("MTF_DIAG_STEP_LOG")) && *v) {
        if ((g_log = fopen(v, "w"))) {
            setvbuf(g_log, NULL, _IOFBF, 1 << 16), any = 1;
            fputs("step\tns\tpictured\tinterval\tdebt_us\tbusy_us\tpad_reads\tworth\twatch\tpresents\trate\tmatch\ttick\n",
                  g_log);
        } else {
            rt_say("draw-skip: cannot write the step log %s; the run goes on without it", v);
        }
    }
    any |= pad_trace_init();
    if ((v = getenv("MTF_DIAG_SPEED_FLIP")) && strtoull(v, NULL, 10) > 0) g_flip = strtoull(v, NULL, 10), any = 1;
    if ((v = getenv("MTF_DIAG_CAP_FLIP")) && strtoull(v, NULL, 10) > 0) {
        g_cap_flip = strtoull(v, NULL, 10), any = 1;
        const char *to = strchr(v, ':');
        if (to && to[1]) snprintf(g_cap_to, sizeof g_cap_to, "%s", to + 1);
    }
    if ((v = getenv("MTF_DIAG_SET")) && *v) load_sets(v), any |= g_nset > 0;
    if (any) {
        pad_trace_enable();
        rt_log("draw-skip (diagnostic): pattern %d from step %llu, a picture costs %.2f ms more, interval %d, %d hitches, "
               "%d settings to set, %d watched items", g_pattern, (unsigned long long)g_from, (double)g_cost_ns / 1e6,
               g_interval, g_nhitch, g_nset, guest_watch_items());
    }
    __atomic_store_n(&g_ready, any ? 1 : -1, __ATOMIC_RELEASE);
}

static int on(void) { return __atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) > 0; }

// A row set to a value through the menu's own path, as a player would; the log says what the menu answered.
static void set_row(uint64_t s, const char *key, const char *to) {
    CfgStore *st = cfg_main();
    char why[192] = "";
    CfgSetResult r = cfg_menu_set(st, cfg_menu_row(st, key), to, why, sizeof why);
    rt_log("draw-skip (diagnostic): step %llu, %s %s through the menu's path: %s", (unsigned long long)s, key, to,
           r == CFG_SET_DONE ? "set" : r == CFG_SET_SAME ? "already" : why);
}

// A setting turned to its other value through the menu's own path.
static void flip(uint64_t s, const char *key, const char *a, const char *b) {
    char now[24];
    if (!strcmp(key, "frame-rate-cap")) snprintf(now, sizeof now, "%lld", cfg_int(key));
    else snprintf(now, sizeof now, "%s", cfg_str(key));
    set_row(s, key, strcmp(now, a) ? a : b);
}

int draw_skip_diag_step(uint64_t s) {
    int r = __atomic_load_n(&g_ready, __ATOMIC_ACQUIRE);
    if (!r) init(), r = __atomic_load_n(&g_ready, __ATOMIC_ACQUIRE);
    if (r < 0) return -1;
    if (g_flip && s >= g_from && !((s - g_from) % g_flip)) flip(s, "game-speed", "realtime", "per-frame");
    if (g_cap_flip && s >= g_from && !((s - g_from) % g_cap_flip)) flip(s, "frame-rate-cap", g_cap_to, "60");
    for (; g_set_at < g_nset && g_set[g_set_at].step <= s; g_set_at++) set_row(s, g_set[g_set_at].row, g_set[g_set_at].value);
    pad_trace_flush(s);
    if (!g_pattern || s < g_from) return -1;
    return (s + g_phase) % (uint64_t)g_pattern != 0;
}

void draw_skip_diag_decided(uint64_t s, int pictured, int interval, uint64_t debt_ns, uint64_t busy_ns) {
    if (!on()) return;
    guest_watch_dump(s);
    if (!g_log) return;
    fprintf(g_log, "%llu\t%llu\t%d\t%d\t%llu\t%llu\t%u\t%d\t", (unsigned long long)s, (unsigned long long)plat_now_ns(),
            pictured, interval, (unsigned long long)(debt_ns / 1000), (unsigned long long)(busy_ns / 1000),
            pad_trace_reads_take(), step_rate_worth());
    guest_watch_write(g_log);
    // the game's presents before this step's decision: a step with a picture shows the next one (the shots' numbers)
    fprintf(g_log, "\t%llu\t%d\t%d\t%d\n", (unsigned long long)__atomic_load_n(&g_presents, __ATOMIC_RELAXED),
            step_rate_now(), step_rate_in_match(), step_rate_tick());
    if (!(s & 255)) fflush(g_log);
}

// The hitch due at step s, once (its next one `every` steps on); 0 when none is due. The present's thread only.
static uint64_t hitch_due(uint64_t s) {
    for (int i = 0; i < g_nhitch; i++)
        if (g_hitch[i].step && s >= g_hitch[i].step) {
            uint64_t ns = g_hitch[i].ns;
            g_hitch[i].step = g_hitch[i].every ? g_hitch[i].step + g_hitch[i].every : 0;
            rt_log("draw-skip (diagnostic): step %llu, a hitch of %.0f ms", (unsigned long long)s, ns / 1e6);
            return ns;
        }
    return 0;
}

void draw_skip_diag_cost(uint64_t step) {
    if (!on()) return;
    __atomic_add_fetch(&g_presents, 1, __ATOMIC_RELAXED);
    int here = !g_cost_outside || !step_rate_in_match();
    uint64_t ns = g_cost_ns && here && step >= g_from && step < g_cost_until ? g_cost_ns : 0;
    ns += hitch_due(step);
    if (ns) plat_sleep_until(plat_now_ns() + ns);
}

int draw_skip_diag_interval(int interval, uint64_t step) {
    return on() && g_interval >= 0 && step >= g_from ? g_interval : interval;
}

void draw_skip_diag_finish(void) {
    if (g_log) fclose(g_log), g_log = NULL;
    guest_watch_finish();
    pad_trace_finish();
}
