// HD rumble's routing (see pad_hd.h). doc: docs/dev/reference/input.md#hd-rumble
//
// State: the controllers the bridge could play, and of each whether it is offered to the bridge and played by it now;
// owned by the bridge's thread. The lowest-numbered player's played one is also published for other threads
// (pad_hd_driven). The players' controllers come from npad.c, read when its change count moves (npad_player_changes,
// an atomic read each round); the bridge is asked every CHECK_NS what it plays.
#include "pad_hd.h"

#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "npad.h"
#include "pad_gamepad.h"

#define MAX_HD 16
#define CHECK_NS 500000000ull   // the longest a controller whose engine started or stopped by itself stays wrong

// ---- the switches: pad_hd.c's copies of `vibration` and `hd-rumble` (atomic; -1 before pad_hd_settings)
static int g_vibration = -1, g_hd = -1;

static int copy(const int *v, const char *key) {
    int on = __atomic_load_n(v, __ATOMIC_RELAXED);
    return on >= 0 ? on : cfg_bool(key);   // a self-test that runs without the run's start
}

int pad_hd_on(void) { return copy(&g_vibration, "vibration") && copy(&g_hd, "hd-rumble"); }

static void on_switch(void *ctx, const char *key, const char *value) {
    int on = strtoll(value, NULL, 0) != 0;
    if (__atomic_exchange_n((int *)ctx, on, __ATOMIC_RELAXED) != on)
        rt_log("input: %s %s: HD rumble is %s", key, on ? "on" : "off", pad_hd_on() ? "on" : "off");
}

void pad_hd_settings(void) {
    cfg_watch("vibration", on_switch, &g_vibration);
    cfg_watch("hd-rumble", on_switch, &g_hd);
    __atomic_store_n(&g_vibration, cfg_bool("vibration"), __ATOMIC_RELAXED);
    __atomic_store_n(&g_hd, cfg_bool("hd-rumble"), __ATOMIC_RELAXED);
}

typedef struct {
    PadDevice *d;
    void *pad;
    int offered;                // the bridge was given it (attach) and keeps trying it, until detach
    int player;                 // the npad it is on (0: No1), -1 none
    int refused;                // the bridge did not play it: it holds no engine others could use (see engine_taken)
} Entry;

static struct {
    HdBridge b;
    int up;
    int enabled;                // the bridge's master switch as last set
    Entry c[MAX_HD];
    int n;
    uint32_t seen;              // npad_player_changes when last looked at
    int dirty;                  // look at the players again at the next update
    uint64_t check_ns;          // when to ask the bridge again what it plays (0: at the next update)
    int dropped;                // atomic: a value found its controller's engine gone (pad_hd_dropped)
    const PadDevice *driven;    // atomic: see pad_hd_driven
} g;

static void publish(void) {
    const Entry *best = NULL;
    for (int k = 0; k < g.n; k++)
        if (pad_gamepad_hd(g.c[k].d) && (!best || g.c[k].player < best->player)) best = &g.c[k];
    __atomic_store_n(&g.driven, best ? best->d : NULL, __ATOMIC_RELEASE);
}

static void let_go(Entry *e) {
    if (!e->offered) return;
    int played = pad_gamepad_hd(e->d);
    pad_gamepad_set_hd(e->d, 0);   // first: from here the game's values go to its motors
    g.b.detach(g.b.ctx, e->pad);
    e->offered = 0;
    publish();
    if (played) rt_log("input: RenHDrum lets %s go: it rumbles plainly", e->d->name);
}

static void let_all_go(void) {
    for (int k = 0; k < g.n; k++) let_go(&g.c[k]);
}

// The controller's device on RenHDrum or on its motors, as the bridge plays it or not now.
static void follow(Entry *e, int on) {
    if (on == pad_gamepad_hd(e->d)) return;
    pad_gamepad_set_hd(e->d, on);
    publish();
    if (on) rt_log("input: RenHDrum plays player %d's %s (HD rumble)", e->player + 1, e->d->name);
    else rt_log("input: RenHDrum no longer plays %s, its motors do", e->d->name);
}

// The bridge has one engine for each family but the DualSense's, which has one per controller (RenHDrum 0.9.1's bridge:
// rh_engine, rh_pro2 and rh_xb against rh_ds_slots). Of two controllers that need the same one, the lower-numbered
// player's gets it and the other is not offered, so the bridge cannot hand it the engine behind our back. A controller
// the bridge refused, or stopped playing, leaves the engine to the next one, until its player or an option changes.
static int one_engine(const Entry *e) { return !(pad_gamepad_family(e->d)->hd_rumble & HD_DUALSENSE); }

static int engine_taken(const Entry *e) {
    if (!one_engine(e)) return 0;
    const GpFamily *f = pad_gamepad_family(e->d);
    for (int k = 0; k < g.n; k++) {
        const Entry *o = &g.c[k];
        if (pad_gamepad_family(o->d) == f && !o->refused && o->player >= 0 && o->player < e->player) return 1;
    }
    return 0;
}

// The bridge plays it or not now. A DualSense not played stays with the bridge, which tries its engine again; one that
// needs a shared engine is taken back, and the players are looked at again for whom the engine can serve.
static void settle(Entry *e, int on) {
    follow(e, on);
    if (on || !one_engine(e)) return;
    e->refused = 1, g.dirty = 1;
    let_go(e);
}

static void offer(Entry *e) {
    e->offered = 1;
    int on = g.b.attach(g.b.ctx, e->pad) != 0;
    if (!on) rt_log("input: RenHDrum does not play player %d's %s: it rumbles plainly", e->player + 1, e->d->name);
    settle(e, on);
}

void pad_hd_start(const HdBridge *b) {
    g.b = *b, g.up = 1, g.dirty = 1, g.check_ns = 0, g.enabled = pad_hd_on();
}

void pad_hd_add(PadDevice *d, void *pad) {
    if (!g.up || g.n == MAX_HD) return;
    g.c[g.n++] = (Entry){.d = d, .pad = pad, .player = -1};
    g.dirty = 1;
}

void pad_hd_remove(PadDevice *d) {
    for (int k = 0; k < g.n; k++) {
        if (g.c[k].d != d) continue;
        let_go(&g.c[k]);
        memmove(&g.c[k], &g.c[k + 1], sizeof g.c[0] * (size_t)(g.n - k - 1));
        g.n--;
        g.dirty = 1;
        return;
    }
}

void pad_hd_recheck(void) {
    g.check_ns = 0;
    for (int k = 0; k < g.n; k++)
        if (g.c[k].refused) g.c[k].refused = 0, g.dirty = 1;
}

// A switch turned off: the controllers are let go first (their motors take the values), then the bridge goes off (its
// engines released, the bridge's own neutral packets). Turned on: the bridge first, then the controllers taken again.
static int switches(void) {
    int on = pad_hd_on();
    if (on == g.enabled) return on;
    if (!on) let_all_go();
    if (g.b.enable) g.b.enable(g.b.ctx, on);
    g.enabled = on, g.dirty = 1;
    pad_hd_recheck();
    rt_log("input: RenHDrum %s (the vibration and hd-rumble settings)",
           on ? "on" : "off: every controller rumbles plainly");
    return on;
}

void pad_hd_dropped(void) { __atomic_store_n(&g.dropped, 1, __ATOMIC_RELEASE); }

static void follow_players(void) {
    const PadDevice *on[PLAYER_NPADS];
    npad_player_devices(on);
    for (int k = 0; k < g.n; k++) {
        int player = -1;
        for (int i = PLAYER_NPADS - 1; i >= 0; i--)
            if (on[i] == g.c[k].d) player = i;
        if (player != g.c[k].player) g.c[k].refused = 0;
        g.c[k].player = player;
    }
    // every engine is freed before one is asked for: two players who swapped need the same one
    for (int k = 0; k < g.n; k++)
        if (g.c[k].player < 0 || engine_taken(&g.c[k])) let_go(&g.c[k]);
    for (int i = 0; i < PLAYER_NPADS; i++)
        for (int k = 0; k < g.n; k++)
            if (g.c[k].player == i && !g.c[k].offered && !g.c[k].refused && !engine_taken(&g.c[k])) offer(&g.c[k]);
    publish();
}

void pad_hd_update(uint64_t now_ns) {
    if (!g.up || !switches()) return;
    uint32_t changes = npad_player_changes();
    if (changes != g.seen || g.dirty) g.seen = changes, g.dirty = 0, follow_players();
    int dropped = __atomic_exchange_n(&g.dropped, 0, __ATOMIC_ACQ_REL);
    if (now_ns < g.check_ns && !dropped) return;
    g.check_ns = now_ns + CHECK_NS;
    for (int k = 0; g.b.active && k < g.n; k++)
        if (g.c[k].offered) settle(&g.c[k], g.b.active(g.b.ctx, g.c[k].pad) != 0);
}

void pad_hd_stop(void) {
    if (!g.up) return;
    let_all_go();
    g.up = 0, g.n = 0;
}

const PadDevice *pad_hd_driven(void) { return __atomic_load_n(&g.driven, __ATOMIC_ACQUIRE); }
