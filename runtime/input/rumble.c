// Plain rumble (see rumble.h). doc: docs/dev/reference/input.md#plain-rumble
//
// Ported from mkw-recomp (https://github.com/adriadam10/mkw-recomp, MIT, Copyright (c) 2026 Adrià) at commit
// 6de36c19aea8e8818a0b20ae403e7e72a40a162a: runtime/sdk/ov/ov_input.c light_share and rumble_update, and
// runtime/input/input.c rumble_motor, with its constants and its defaults (strength 130 %, curve 0.6). Reorganised as a
// state per controller (mkw-recomp keeps one per player beside its nn::hid overrides) and its timing driven by hid's
// sampling rounds; the racing-wheel and trigger outputs of the original are not part of this game's devices.
#include "rumble.h"

#include <math.h>
#include <stdlib.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"

static float clamp01(float v) { return v > 0 ? (v < 1 ? v : 1) : 0; }   // NaN -> 0

float rumble_light_share(float f) { return f > 160 ? (f < 320 ? log2f(f / 160) : 1) : 0; }

uint16_t rumble_motor(float a, float curve, float strength) {
    if (!(a > 0) || !(strength > 0)) return 0;
    float v = powf(a > 1 ? 1 : a, curve) * strength * 65535.0f + 0.5f;
    return v >= 65535.0f ? 65535 : (uint16_t)v;
}

void rumble_mix(const PadVibration v[2], const int live[2], float *heavy, float *light) {
    float h = 0, l = 0;
    for (int s = 0; s < 2; s++) {
        if (!live[s]) continue;
        float al = clamp01(v[s].amp_low), ah = clamp01(v[s].amp_high);
        float sl = rumble_light_share(v[s].freq_low), sh = rumble_light_share(v[s].freq_high);
        float hs = sqrtf(al * (1 - sl) * al * (1 - sl) + ah * (1 - sh) * ah * (1 - sh));
        float ls = sqrtf(al * sl * al * sl + ah * sh * ah * sh);
        if (hs > h) h = hs;
        if (ls > l) l = ls;
    }
    *heavy = clamp01(h), *light = clamp01(l);
}

void rumble_value(Rumble *r, int side, const PadVibration *v) {
    if (side < 0 || side > 1) return;
    PadVibration c = *v;
    if (!isfinite(c.amp_low) || !isfinite(c.amp_high) || !isfinite(c.freq_low) || !isfinite(c.freq_high))
        c = (PadVibration){0, 160, 0, 320};   // the console's neutral value
    r->v[side] = c;
    r->fresh[side] = 1;
}

static int g_strength = -1;   // atomic: the percent; -1 before rumble_settings (a self-test without the run's start)

int rumble_strength_percent(void) {
    int s = __atomic_load_n(&g_strength, __ATOMIC_RELAXED);
    return s >= 0 ? s : (int)cfg_int("rumble-strength");
}

static void on_strength(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int v = (int)strtol(value, NULL, 0);
    if (__atomic_exchange_n(&g_strength, v, __ATOMIC_RELAXED) != v) rt_log("input: plain rumble at %d %% (%s)", v, key);
}

void rumble_settings(void) {
    cfg_watch("rumble-strength", on_strength, NULL);
    __atomic_store_n(&g_strength, (int)cfg_int("rumble-strength"), __ATOMIC_RELAXED);
}

int rumble_round(Rumble *r, uint64_t now, int quiet, uint16_t *low, uint16_t *high, uint32_t *ms) {
    int live[2];
    for (int s = 0; s < 2; s++) {
        if (r->fresh[s]) r->at[s] = now, r->fresh[s] = 0, r->seen[s] = 1;
        live[s] = r->seen[s] && now - r->at[s] <= RUMBLE_STALE_NS;
    }
    float heavy, light, strength = (float)rumble_strength_percent() / 100.0f;
    rumble_mix(r->v, live, &heavy, &light);
    uint16_t lo = quiet ? 0 : rumble_motor(heavy, RUMBLE_CURVE, strength);
    uint16_t hi = quiet ? 0 : rumble_motor(light, RUMBLE_CURVE, strength);
    int changed = lo != r->sent[0] || hi != r->sent[1], on = lo || hi;
    uint64_t since = r->sent_any ? now - r->sent_ns : UINT64_MAX;
    // a change that stops is sent at once, a change that plays after the minimum gap; an unchanged value again only
    // while it plays, after the refresh period (mkw-recomp's rumble_update)
    if (changed ? on && since < RUMBLE_MIN_GAP_NS : !on || since < RUMBLE_REFRESH_NS) return 0;
    r->sent[0] = lo, r->sent[1] = hi, r->sent_ns = now, r->sent_any = 1;
    *low = lo, *high = hi, *ms = on ? RUMBLE_SEND_MS : 0;
    return 1;
}
