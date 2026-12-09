// HD rumble's routing (see pad_hd.h). doc: docs/dev/reference/input.md#hd-rumble
//
// State: the controllers the bridge could play and which one it plays, owned by the bridge's thread; the one it plays
// is also published for other threads (pad_hd_driven). Player 1's controller comes from npad.c, read when its change
// count moves (npad_player1_changes, an atomic read each round), so a round with no change costs nothing.
#include "pad_hd.h"

#include <string.h>

#include "base/log.h"
#include "npad.h"
#include "pad_gamepad.h"

#define MAX_HD 16

static struct {
    HdBridge b;
    int up;
    struct {
        PadDevice *d;
        void *pad;
    } c[MAX_HD];
    int n, owner;               // owner: the index in c of the controller the bridge plays, -1 none
    uint32_t seen;              // npad_player1_changes when last looked at
    int dirty;                  // look again at the next update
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
    g.b = *b, g.up = 1, g.dirty = 1;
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

void pad_hd_update(void) {
    if (!g.up) return;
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
