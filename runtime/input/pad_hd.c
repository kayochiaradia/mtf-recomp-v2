// HD rumble's routing (see pad_hd.h). doc: docs/dev/reference/input.md#hd-rumble
//
// State: the controllers the bridge could play and which one it plays, owned by the bridge's thread; the one it plays
// is also published for other threads (pad_hd_driven). Player 1's controller comes from npad.c, read when its change
// count moves (npad_player1_changes, an atomic read each round), so a round with no change costs nothing.
#include "pad_hd.h"

#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/log.h"
#include "npad.h"
#include "pad_gamepad.h"

#define MAX_HD 16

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

static struct {
    HdBridge b;
    int up;
    int enabled;                // the bridge's master switch as last set
    struct {
        PadDevice *d;
        void *pad;
    } c[MAX_HD];
    int n, owner;               // owner: the index in c of the controller the bridge plays, -1 none
    uint32_t seen;              // npad_player1_changes when last looked at
    int dirty;                  // look again at the next update
    int recheck;                // ask the bridge again whether it plays the controller it holds (pad_hd_recheck)
    const PadDevice *driven;    // atomic: c[owner].d
} g = {.owner = -1};

static void publish(void) {
    __atomic_store_n(&g.driven, g.owner >= 0 ? g.c[g.owner].d : NULL, __ATOMIC_RELEASE);
}

static void let_go(void) {
    if (g.owner < 0) return;
    PadDevice *d = g.c[g.owner].d;
    pad_gamepad_set_hd(d, 0);   // first: from here the game's values go to its motors
    g.b.detach(g.b.ctx, g.c[g.owner].pad);
    g.owner = -1;
    publish();
    rt_log("input: RenHDrum lets %s go: it rumbles plainly", d->name);
}

static void take(int k) {
    PadDevice *d = g.c[k].d;
    if (!g.b.attach(g.b.ctx, g.c[k].pad)) {
        rt_log("input: RenHDrum did not take %s (player 1's): it rumbles plainly", d->name);
        return;
    }
    g.owner = k;
    pad_gamepad_set_hd(d, 1);
    publish();
    rt_log("input: RenHDrum plays player 1's %s (HD rumble); the other controllers rumble plainly", d->name);
}

void pad_hd_start(const HdBridge *b) {
    g.b = *b, g.up = 1, g.dirty = 1, g.enabled = pad_hd_on();
}

void pad_hd_add(PadDevice *d, void *pad) {
    if (!g.up || g.n == MAX_HD) return;
    g.c[g.n].d = d, g.c[g.n].pad = pad, g.n++;
    g.dirty = 1;
}

void pad_hd_remove(PadDevice *d) {
    for (int k = 0; k < g.n; k++) {
        if (g.c[k].d != d) continue;
        if (g.owner == k) let_go();
        if (g.owner > k) g.owner--;
        memmove(&g.c[k], &g.c[k + 1], sizeof g.c[0] * (size_t)(g.n - k - 1));
        g.n--;
        publish();
        g.dirty = 1;
        return;
    }
}

// A switch turned off: the controller is let go first (its motors take the values), then the bridge goes off (its
// engines released, the bridge's own neutral packets). Turned on: the bridge first, then player 1's controller taken.
static int switches(void) {
    int on = pad_hd_on();
    if (on == g.enabled) return on;
    if (!on) let_go();
    if (g.b.enable) g.b.enable(g.b.ctx, on);
    g.enabled = on, g.dirty = 1;
    rt_log("input: RenHDrum %s (the vibration and hd-rumble settings)",
           on ? "on" : "off: every controller rumbles plainly");
    return on;
}

void pad_hd_recheck(void) { g.recheck = 1; }

// The controller RenHDrum holds, its device switched to RenHDrum or to its motors as the bridge plays it or not now.
static void follow_active(void) {
    g.recheck = 0;
    if (g.owner < 0 || !g.b.active) return;
    PadDevice *d = g.c[g.owner].d;
    int on = g.b.active(g.b.ctx, g.c[g.owner].pad) != 0;
    if (on == pad_gamepad_hd(d)) return;
    pad_gamepad_set_hd(d, on);
    rt_log("input: RenHDrum %s %s (its settings)", on ? "plays" : "no longer plays, its motors do:", d->name);
}

void pad_hd_update(void) {
    if (!g.up || !switches()) return;
    if (g.recheck) follow_active();
    uint32_t changes = npad_player1_changes();
    if (changes == g.seen && !g.dirty) return;
    g.seen = changes, g.dirty = 0;
    const PadDevice *p1 = npad_player1_device();
    int want = -1;
    for (int k = 0; k < g.n && want < 0; k++)
        if (g.c[k].d == p1) want = k;
    if (want == g.owner) return;
    let_go();
    if (want >= 0) take(want);
}

void pad_hd_stop(void) {
    if (!g.up) return;
    let_go();
    g.up = 0, g.n = 0;
}

const PadDevice *pad_hd_driven(void) { return __atomic_load_n(&g.driven, __ATOMIC_ACQUIRE); }
