// The hits' pulses (see hit_vibration.h). doc: docs/dev/reference/input.md#hit-vibration
#include "hit_vibration.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "rumble.h"

#define HIT_LINES 600   // of the log, in a run

// ---- the options: our copies (atomic; -1 before hit_vibration_settings)
static const char *const ON_KEYS[HIT_PLAYERS] = {"hit-vibration1", "hit-vibration2", "hit-vibration3",
                                                 "hit-vibration4"};
static const char *const STRENGTH_KEYS[HIT_PLAYERS] = {"hit-vibration-strength1", "hit-vibration-strength2",
                                                       "hit-vibration-strength3", "hit-vibration-strength4"};
static int g_on[HIT_PLAYERS] = {-1, -1, -1, -1}, g_strength[HIT_PLAYERS] = {-1, -1, -1, -1}, g_charge = -1;
static int g_all = -1;       // hit-vibration, the switch over the players' own

static int copy(const int *v, const char *key) {
    int now = __atomic_load_n(v, __ATOMIC_RELAXED);
    return now >= 0 ? now : (int)cfg_int(key);   // a self-test that runs without the run's start
}
static void on_change(void *ctx, const char *key, const char *value) {
    (void)key;
    __atomic_store_n((int *)ctx, (int)strtoll(value, NULL, 0), __ATOMIC_RELAXED);
}
static void watch(const char *key, int *v) {
    cfg_watch(key, on_change, v);
    __atomic_store_n(v, (int)cfg_int(key), __ATOMIC_RELAXED);
}
static int cap_there(void *ctx) {
    (void)ctx;
    return match_events_there();
}

void hit_vibration_settings(void) {
    for (int p = 0; p < HIT_PLAYERS; p++) watch(ON_KEYS[p], &g_on[p]), watch(STRENGTH_KEYS[p], &g_strength[p]);
    watch("hit-vibration", &g_all), watch("hit-vibration-charge", &g_charge);
    cfg_capability_provide(CFG_CAP_HIT_VIBRATION, cap_there, NULL);
}

// ---- what a hit feels like. doc: docs/dev/reference/input.md#hit-vibration
// A hit has a power, 0 to 1: its class's least, more by the ball's speed, more for a charge. The power sets how strong
// the pulse is and how long, over the widest range a controller gives; the class sets the two notes.
typedef struct {
    const char *name;
    float share, low_hz, high_hz;   // the low note's share of the strength (the high one has the rest), the two notes
    float least, by_speed;          // the power at KMH_LEAST, and what the fastest ball adds
    float extra;                    // how much of a charge's or a strong button's part it takes
} Feel;
static const Feel SMASH = {"smash", 0.80f, 90, 220, 0.80f, 0.20f, 1}, FLAT = {"flat", 0.75f, 100, 250, 0.30f, 0.45f, 1},
                  SERVE = {"serve", 0.75f, 100, 250, 0.35f, 0.45f, 1},
                  TOPSPIN = {"topspin", 0.60f, 130, 280, 0.22f, 0.45f, 1},
                  SLICE = {"slice", 0.40f, 160, 350, 0.14f, 0.40f, 1},
                  TOUCH = {"lob or drop shot", 0.30f, 160, 320, 0, 0.15f, 0.5f},
                  REACH = {"reach", 0.30f, 160, 380, 0.05f, 0.15f, 0.5f},
                  FEVER = {"Fever Shot", 0.80f, 80, 200, 1, 0, 1};

#define KMH_LEAST 48.0f      // the speeds measured in a match: 48 to 170 km/h
#define KMH_RANGE 112.0f
#define POWER_FULL 0.25f     // a full charge
#define POWER_CHARGE 0.15f   // a longest charge let go just before it is full; a shorter one, its part of it
#define CHARGE_STEPS 40.0f
#define POWER_STRONG 0.08f   // a double tap of the button
#define POWER_RATING 0.10f   // each step of a serve's rating
#define LEVEL_LEAST 0.12f    // the softest hit's strength; the hardest's is 1
#define MS_LEAST 30.0f
#define MS_MORE 90.0f
#define FEVER_AGAIN_MS 150   // a Fever Shot's second blow
#define SERVE_AGAIN_MS 140   // the best serve's second tap
#define SERVE_AGAIN_LONG_MS 30
#define FULL_LEVEL 0.20f     // the touch of a charge that filled
#define FULL_HZ 320
#define FULL_MS 25
#define MOTOR_LONGER 1.6f
#define MOTOR_LEAST 0.30f    // a motor does not turn for less

static const Feel *feel_of(const MatchEvent *e) {
    if (e->fever) return &FEVER;
    switch (e->shot) {
    case 0x1E: case 0x1F: case 0x2A: return &SMASH;
    case 3: case 8: case 0xE: case 0x12: return &FLAT;
    case 0x20: case 0x21: case 0x22: return &SERVE;
    case 2: case 7: case 0xD: case 0x11: return &SLICE;
    case 4: case 5: case 0x1C: case 0x1D: return &TOUCH;
    case 0x26: case 0x27: case 0x28: return &REACH;
    default: return &TOPSPIN;   // 1, 6, 0xC, 0x10, and a shot nobody has listed
    }
}
static int strong(int shot) { return (shot >= 6 && shot <= 8) || (shot >= 0x10 && shot <= 0x12); }

static float bounded(float v) { return v > 0 ? v < 1 ? v : 1 : 0; }   // a NaN is 0

static float power_of(const MatchEvent *e) {
    const Feel *f = feel_of(e);
    float extra = e->charged ? POWER_FULL : POWER_CHARGE * bounded((float)e->charge / CHARGE_STEPS);
    if (strong(e->shot)) extra += POWER_STRONG;
    extra += POWER_RATING * (float)e->serve_rating;
    return bounded(f->least + f->by_speed * bounded((e->kmh - KMH_LEAST) / KMH_RANGE) + f->extra * extra);
}
float hit_vibration_level(const MatchEvent *e) { return LEVEL_LEAST + (1 - LEVEL_LEAST) * power_of(e); }

int hit_vibration_pulse_for(const MatchEvent *e, HitPulse *out) {
    memset(out, 0, sizeof *out);
    int p = e->npad;
    if (p < 0 || p >= HIT_PLAYERS || !copy(&g_all, "hit-vibration") || !copy(&g_on[p], ON_KEYS[p])) return 0;
    float gain = (float)copy(&g_strength[p], STRENGTH_KEYS[p]) / 100;
    if (!(gain > 0)) return 0;
    if (e->kind == MATCH_CHARGE_FULL) {
        if (!copy(&g_charge, "hit-vibration-charge")) return 0;
        out->taps = 1;
        out->tap[0].high = bounded(FULL_LEVEL * gain), out->tap[0].freq_high = FULL_HZ;
        out->tap[0].freq_low = 160, out->tap[0].ms = FULL_MS;
        return 1;
    }
    const Feel *f = feel_of(e);
    float level = bounded(hit_vibration_level(e) * gain);
    out->taps = 1;
    out->tap[0].low = level * f->share, out->tap[0].freq_low = f->low_hz;
    out->tap[0].high = level * (1 - f->share), out->tap[0].freq_high = f->high_hz;
    out->tap[0].ms = (int)(MS_LEAST + MS_MORE * power_of(e) + 0.5f);
    if (e->fever) {
        out->tap[1] = out->tap[0], out->tap[1].at_ms = FEVER_AGAIN_MS, out->taps = 2;
    } else if (e->serve_rating >= 2) {
        out->tap[1] = out->tap[0], out->tap[1].low = 0, out->tap[1].high = level / 2;
        out->tap[1].at_ms = SERVE_AGAIN_MS, out->tap[1].ms = SERVE_AGAIN_LONG_MS, out->taps = 2;
    }
    return 1;
}

// The amplitude a controller plays as strongly as `level` (0 to 1): its law undone.
float hit_vibration_amp(PadVibLaw law, float level) {
    level = bounded(level);
    if (law == PAD_LAW_DUALSENSE) return powf(level / 3.5f, 4.0f / 3);
    if (law == PAD_LAW_MOTORS) return powf(level / 1.3f, 1 / RUMBLE_CURVE);   // at its default strength, 130 %
    return level;
}

// ---- the pulse of each npad, under npad.c's lock
static struct {
    struct { HitPulse p; PadVibLaw law; uint64_t start_ns; int on; } np[HIT_PLAYERS];
    uint64_t count[HIT_PLAYERS];
    int lines;
} g;
static const PadVibration NEUTRAL = {0, 160, 0, 320};

void hit_vibration_strike(int npad, const HitPulse *p, PadVibLaw law, uint64_t now_ns) {
    if (npad < 0 || npad >= HIT_PLAYERS || !p->taps) return;
    g.np[npad].p = *p, g.np[npad].law = law, g.np[npad].start_ns = now_ns, g.np[npad].on = 1;
    for (int k = 0; law == PAD_LAW_MOTORS && k < p->taps; k++) {
        __typeof__(g.np[npad].p.tap[0]) *t = &g.np[npad].p.tap[k];
        float level = t->low + t->high, turns = level > 0 ? (MOTOR_LEAST + (1 - MOTOR_LEAST) * level) / level : 0;
        t->low *= turns, t->high *= turns, t->ms = (int)((float)t->ms * MOTOR_LONGER);
    }
    g.count[npad]++;
}

int hit_vibration_active(int npad) { return npad >= 0 && npad < HIT_PLAYERS && g.np[npad].on; }
void hit_vibration_end(int npad) { if (npad >= 0 && npad < HIT_PLAYERS) g.np[npad].on = 0; }

int hit_vibration_now(int npad, uint64_t now_ns, PadVibration *out) {
    *out = NEUTRAL;
    if (!hit_vibration_active(npad)) return 0;
    const HitPulse *p = &g.np[npad].p;
    float ms = now_ns > g.np[npad].start_ns ? (float)(now_ns - g.np[npad].start_ns) / 1e6f : 0;
    int lasts = 0;
    for (int k = 0; k < p->taps; k++) {
        float at = (float)p->tap[k].at_ms, len = (float)p->tap[k].ms;
        lasts |= ms < at + len;
        if (ms < at || ms >= at + len) continue;
        float still = len / 3, past = ms - at - still;   // whole for its first third, then it dies away
        float left = past > 0 ? expf(-past / (len / 4)) : 1;
        PadVibLaw law = g.np[npad].law;
        PadVibration v = {hit_vibration_amp(law, p->tap[k].low * left), p->tap[k].freq_low,
                          hit_vibration_amp(law, p->tap[k].high * left), p->tap[k].freq_high};
        hit_vibration_mix(out, &v);   // taps a motor made long enough to overlap: the stronger
    }
    return lasts;
}

void hit_vibration_mix(PadVibration *v, const PadVibration *pulse) {
    if (pulse->amp_low > v->amp_low) v->amp_low = pulse->amp_low, v->freq_low = pulse->freq_low;
    if (pulse->amp_high > v->amp_high) v->amp_high = pulse->amp_high, v->freq_high = pulse->freq_high;
}

void hit_vibration_say(const MatchEvent *e, const HitPulse *p, PadVibLaw law) {
    static const char *const LAWS[] = {"HD rumble", "a DualSense's HD rumble", "motors"};
    if (g.lines++ >= HIT_LINES) return;
    float low = hit_vibration_amp(law, p->tap[0].low), high = hit_vibration_amp(law, p->tap[0].high);
    if (e->kind == MATCH_CHARGE_FULL)
        rt_log("hid: pulse: player %d, the charge is full (%d steps): strength %.2f for %d ms", e->npad + 1, e->charge,
               (double)(p->tap[0].low + p->tap[0].high), p->tap[0].ms);
    else
        rt_log("hid: pulse: player %d, %s (%#x), %.0f km/h, charge %d%s, rating %d: strength %.2f for %d ms%s, sent as "
               "%.3f and %.3f to %s", e->npad + 1, feel_of(e)->name, (unsigned)e->shot, (double)e->kmh, e->charge,
               e->charged ? " (full)" : "", e->serve_rating, (double)(p->tap[0].low + p->tap[0].high), p->tap[0].ms,
               p->taps > 1 ? ", twice" : "", (double)low, (double)high, LAWS[law]);
}

void hit_vibration_report(void) {
    for (int p = 0; p < HIT_PLAYERS; p++)
        if (g.count[p]) rt_log("hid: %llu hit pulses, player %d", (unsigned long long)g.count[p], p + 1);
}

void hit_vibration_test_reset(void) { memset(&g, 0, sizeof g); }
