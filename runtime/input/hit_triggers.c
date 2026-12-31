// The triggers' effects (see hit_triggers.h). doc: docs/dev/reference/input.md#charging-on-the-triggers
#include "hit_triggers.h"

#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "hit_vibration.h"
#include "match_events.h"
#include "npad.h"
#include "pad_buttons.h"

#define MAX_PADS 8
#define MOST 8                      // the strengths of the controller's two effects go from 1 to 8
#define CHARGE_STEPS 40             // the longest charge: 20 or 40 steps, which one is not known before it is full
#define SHAKE_HZ 30                 // RenHDrum keeps its own trigger effects at 40 Hz or less
#define SHAKE_LEAST_MS 60
#define SHAKE_MORE_MS 90
#define FULL_SHAKE_MS 50
#define FULL_SHAKE 5
#define FREE_AGAIN_NS 100000000ull  // a trigger let go is told so twice: SDL does not say when a write was lost
#define RETRY_NS 500000000ull       // a controller that refused an effect is asked again
#define MAX_LINES 400               // of the log, in a run

typedef enum { FREE, LOAD, SHAKE } Kind;
typedef struct { Kind kind; int strength; } Effect;
typedef struct {
    PadDevice *d;
    void *pad;
    int npad;                       // its player's, -1 none
    Effect shown[2];                // what each trigger plays, 0 L2 and 1 R2
    uint64_t free_again_ns[2];      // when to send FREE a second time, 0: it was
    uint64_t retry_ns;
    int shake, sides;               // the shake playing: its strength, the triggers it is on (bit 0 L2, bit 1 R2)
    uint64_t shake_end_ns;
    int held;                       // it had a load at the last round
} Pad;

static int g_on = -1;               // atomic: our copy of hit-triggers; -1 before hit_triggers_settings
static int g_pads;                  // atomic: how many DualSenses are open, for the menu
static struct {                     // the gamepads thread only
    TriggerSink s;
    int up, own, n, lines;
    Pad p[MAX_PADS];
    uint32_t seen;                  // npad_player_changes when last looked at
    int look;                       // the players are to be looked at again
    const char *state;              // the last reason said
    unsigned long long sent, refused, loads, shakes, still;
} g;

static int option_on(void) {
    int on = __atomic_load_n(&g_on, __ATOMIC_RELAXED);
    return on >= 0 ? on : cfg_bool("hit-triggers");
}
static void on_change(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    __atomic_store_n(&g_on, strtoll(value, NULL, 0) != 0, __ATOMIC_RELAXED);
}
static int cap_dualsense(void *ctx) {
    (void)ctx;
    return __atomic_load_n(&g_pads, __ATOMIC_ACQUIRE) > 0;
}
void hit_triggers_settings(void) {
    cfg_watch("hit-triggers", on_change, NULL);
    __atomic_store_n(&g_on, cfg_bool("hit-triggers"), __ATOMIC_RELAXED);
    cfg_capability_provide(CFG_CAP_DUALSENSE, cap_dualsense, NULL);
}

// ---- the controller's bytes: 0x21 resists and 0x26 shakes, in ten zones of the pull, 3 bits of strength each; 0x05
// lets go (the layout RenHDrum's trigger_effect.rs writes; the whole pull is every zone)
static void effect_bytes(const Effect *e, uint8_t out[11]) {
    memset(out, 0, 11);
    out[0] = 0x05;
    if (e->kind == FREE || e->strength < 1) return;
    uint32_t zones = 0;
    for (int z = 0; z < 10; z++) zones |= (uint32_t)(e->strength - 1) << (3 * z);
    out[0] = e->kind == LOAD ? 0x21 : 0x26, out[1] = 0xff, out[2] = 0x03;
    memcpy(out + 3, &zones, 4);
    if (e->kind == SHAKE) out[9] = SHAKE_HZ;
}

static int send(Pad *p, int sides, const Effect want[2]) {   // only the triggers are enabled in the report
    uint8_t r[TRIGGER_REPORT] = {0};
    if (sides & 2) r[0] |= 0x04, effect_bytes(&want[1], r + 10);
    if (sides & 1) r[0] |= 0x08, effect_bytes(&want[0], r + 21);
    if (g.s.send(g.s.ctx, p->pad, r)) return g.sent++, 1;
    if (!g.refused++) rt_say("input: %s did not take a trigger effect: its triggers stay as they are", p->d->name);
    return 0;
}

static void show(Pad *p, const Effect want[2], uint64_t now) {
    int sides = 0;
    if (now < p->retry_ns) return;
    for (int k = 0; k < 2; k++) {
        int same = want[k].kind == p->shown[k].kind && want[k].strength == p->shown[k].strength;
        int again = same && p->free_again_ns[k] && now >= p->free_again_ns[k];
        if (!same || again) sides |= 1 << k;
    }
    if (!sides) return;
    if (!send(p, sides, want)) {
        p->retry_ns = now + RETRY_NS;
        return;
    }
    for (int k = 0; k < 2; k++) {
        if (!(sides >> k & 1)) continue;
        int stopped = want[k].kind == FREE && p->shown[k].kind != FREE;
        p->free_again_ns[k] = stopped ? now + FREE_AGAIN_NS : 0, p->shown[k] = want[k];
    }
}

static void let_go(Pad *p, uint64_t now) {
    static const Effect NONE[2];
    p->shake_end_ns = 0, p->held = 0;
    show(p, NONE, now);
}

// ---- the match
static const char *sides_name(int sides) { return sides == 1 ? "L2" : sides == 2 ? "R2" : "L2 and R2"; }

// The controller's own triggers among the game's buttons a shot is made with, after the player's layout (the
// gamepad-map option): bit 0 L2, bit 1 R2.
static int sides_of(const Pad *p, int buttons) {
    PadLayout l = p->d->own_layout ? pad_layout_now() : PAD_LAYOUT_USUAL;
    int sides = 0;
    for (int t = 0; t < PAD_BUTTON_COUNT; t++) {
        if (!(buttons >> t & 1)) continue;
        uint32_t from = 1u << pad_layout_source(l, t);
        sides |= from == PAD_ZL ? 1 : from == PAD_ZR ? 2 : 0;
    }
    return sides;
}

// How hard the hit is on the trigger that made it. A lob and a drop shot are soft hits in the hand whatever the charge,
// so the charge counts for most here.
static float shake_level(const MatchEvent *e) {
    float charge = (float)e->charge / CHARGE_STEPS, level = 0.3f + 0.5f * (e->charged || charge > 1 ? 1 : charge);
    float hit = hit_vibration_level(e);
    level += 0.2f * hit;
    return level > hit ? level : hit;
}

static void shake(Pad *p, const MatchEvent *e, uint64_t now) {
    int hit = e->kind == MATCH_HIT, sides = sides_of(p, e->buttons), ms = FULL_SHAKE_MS, strength = FULL_SHAKE;
    if (hit) p->shake_end_ns = 0;   // a new shot: what the last one left ends
    if (!sides) {
        g.still += (unsigned)hit;
        return;
    }
    if (hit) {
        float level = shake_level(e);
        ms = SHAKE_LEAST_MS + (int)(SHAKE_MORE_MS * level), strength = 1 + (int)((MOST - 1) * level + 0.5f);
    }
    p->shake = strength, p->sides = sides, p->shake_end_ns = now + (uint64_t)ms * 1000000u;
    g.shakes++;
    if (g.lines++ < MAX_LINES)
        rt_log("input: triggers: player %d's %s shake %d of 8 for %d ms (%s)", e->npad + 1, sides_name(sides), strength,
               ms, hit ? "the hit it made" : "its charge is full");
}

static void play(Pad *p, const MatchHold *h, uint64_t now) {
    Effect want[2] = {{FREE, 0}, {FREE, 0}};
    int sides = h->p[p->npad].held ? sides_of(p, h->p[p->npad].buttons) : 0;
    if (sides && !p->held) {
        g.loads++;
        if (g.lines++ < MAX_LINES)
            rt_log("input: triggers: player %d's %s get harder: it charges a shot", p->npad + 1, sides_name(sides));
    }
    p->held = sides != 0;
    int load = 1 + (MOST - 1) * h->p[p->npad].charge / CHARGE_STEPS;
    load = h->p[p->npad].full ? MOST : load < MOST ? load : MOST - 1;   // the last step comes with the game's glow
    for (int k = 0; k < 2; k++) {
        if (now < p->shake_end_ns && p->sides >> k & 1) want[k] = (Effect){SHAKE, p->shake};
        else if (sides >> k & 1) want[k] = (Effect){LOAD, load};
    }
    show(p, want, now);
}

static void follow_players(void) {
    uint32_t changes = npad_player_changes();
    if (changes == g.seen && !g.look) return;
    g.seen = changes, g.look = 0;
    for (int k = 0; k < g.n; k++) {
        int i = npad_player_of(g.p[k].d);
        g.p[k].npad = i < MATCH_PLAYERS ? i : -1;
    }
}

// Why the triggers are free, or that a match drives them: said when it changes, so a run's log answers for them.
static void say_state(const char *why) {
    if (g.state && !strcmp(g.state, why)) return;
    g.state = why;
    if (g.lines++ < MAX_LINES) rt_log("input: triggers: %s", why);
}
static const char *state_of(int on, const MatchHold *h) {
    int players = 0;
    for (int k = 0; k < g.n; k++) players += g.p[k].npad >= 0;
    return !on ? "off (the hit-triggers setting)" : !g.n ? "free: no DualSense is connected"
           : !players ? "free: no player has a DualSense" : h->quiet ? h->quiet
           : !h->in_play ? "free: no point is being played"
           : "a point is being played: each follows the shots made with it";
}

void hit_triggers_round(uint64_t now) {
    if (!g.up) return;
    MatchEvent e;
    MatchHold h;
    // RenHDrum's own effects (HD Haptics+) would kick both triggers at every hit's vibration.
    int on = option_on(), own = on && g.n;
    follow_players();
    match_events_hold(&h);
    if (own != g.own && g.s.own) g.s.own(g.s.ctx, own);
    g.own = own;
    say_state(state_of(on, &h));
    while (match_events_next(MATCH_READER_TRIGGERS, &e))   // taken while off too: nothing old plays when it is on again
        for (int k = 0; on && k < g.n; k++)
            if (g.p[k].npad == e.npad) shake(&g.p[k], &e, now);
    for (int k = 0; k < g.n; k++) {
        Pad *p = &g.p[k];
        if (on && h.in_play && p->npad >= 0) play(p, &h, now);
        else let_go(p, now);
    }
}

// ---- the controllers
void hit_triggers_start(const TriggerSink *s) {
    memset(&g, 0, sizeof g);
    g.s = *s, g.up = 1;
    __atomic_store_n(&g_pads, 0, __ATOMIC_RELEASE);
}
void hit_triggers_add(PadDevice *d, void *pad) {
    if (!g.up || g.n == MAX_PADS) return;
    g.p[g.n++] = (Pad){.d = d, .pad = pad, .npad = -1};
    g.look = 1;
    __atomic_store_n(&g_pads, g.n, __ATOMIC_RELEASE);
}
void hit_triggers_remove(PadDevice *d) {
    for (int k = 0; k < g.n; k++) {
        if (g.p[k].d != d) continue;
        g.p[k] = g.p[--g.n];
        __atomic_store_n(&g_pads, g.n, __ATOMIC_RELEASE);
        return;
    }
}
void hit_triggers_stop(void) {
    if (!g.up) return;
    for (int k = 0; k < g.n; k++) g.p[k].retry_ns = 0, let_go(&g.p[k], 0);
    if (g.own && g.s.own) g.s.own(g.s.ctx, 0);
    if (g.sent || g.refused || g.still)
        rt_log("input: triggers: %llu charges and %llu shakes played, %llu effects sent, %llu refused; %llu hits made "
               "with other buttons", g.loads, g.shakes, g.sent, g.refused, g.still);
    g.up = 0, g.n = 0, g.own = 0;
    __atomic_store_n(&g_pads, 0, __ATOMIC_RELEASE);
}
