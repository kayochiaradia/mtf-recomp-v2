// HD rumble's settings page (see pad_hd_page.h). doc: docs/dev/reference/input.md#hd-rumbles-page
//
// State: the source and the shown options' indices, set once on the gamepads thread before any reader can see them
// (`up` is published last); the queue of changes under its own lock, a leaf (no other lock is taken while it is held;
// the source is called outside it); the test vibration, the gamepads thread's alone.
#include "pad_hd_page.h"

#include <stdio.h>
#include <string.h>

#include "base/log.h"
#include "npad.h"
#include "pad_gamepad.h"
#include "pad_hd.h"
#include "platform/platform.h"

#define MAX_OPTIONS 64
#define QUEUE 16
enum { REQ_SET, REQ_RESET, REQ_TEST };

static struct {
    HdOptionsSource s;
    int up;                       // atomic: the source and the list below are ready
    int n, src[MAX_OPTIONS];      // the shown options: their indices in the source's table
    PlatMutex lock;               // the queue
    struct {
        int kind, option, value;
    } q[QUEUE];
    int nq;
    int testing;                  // the gamepads thread: the test vibration runs
    uint64_t test_ns;
    int in_use;                   // atomic: in_use_round's packed view
} g = {.lock = PLAT_MUTEX_INIT};

// This game's choices over RenHDrum's table, the one place that names its keys. Everything else is the table's.
// doc: docs/dev/reference/input.md#hd-rumbles-page
typedef struct {
    const char *key;
    int show;               // AS_TABLE, NEVER, or ALWAYS: also a row of the game's sounds, which we give here
    int def;                // the value this host starts from and resets to; CORE_DEF: RenHDrum's
    unsigned devices;       // only these of the row's families; 0: all of them
    const char *requires;   // the row it depends on here; NULL: RenHDrum's
    int held;               // def is the only value: put back at every start, whatever the player's file says
} HostChoice;
#define CORE_DEF (-1)
enum { AS_TABLE, NEVER, ALWAYS };
static const HostChoice CHOICES[] = {
    // the switch is ours: the hd-rumble setting
    {"enable_hd_rumble", NEVER, CORE_DEF, 0, NULL, 0},
    // Its triggers and speaker follow the game's rumble, and this game sends almost none in play: 706 of 72,974 values
    // were not neutral, all before the match (an older build, 2026-12-10, notes/plano-18). On, the triggers would kick
    // in the menus and do nearly nothing on court: offered, and off until the player turns it on.
    {"dualsense_hd_haptics", AS_TABLE, 0, 0, NULL, 0},
    // The controller's speaker plays the game's own sounds or nothing (pad_speaker.c): never the clicks RenHDrum makes
    // from the vibration, and its switch for the game's sounds stays on, as ours (pad-speaker) decides.
    {"dualsense_speaker_taps", NEVER, 0, 0, NULL, 1},
    {"dualsense_speaker_taps_volume", NEVER, CORE_DEF, 0, NULL, 0},
    {"dualsense_game_sounds", NEVER, 1, 0, NULL, 1},
    // the volume of the hits' sounds on the controller; their classes and preset have no use here
    {"dualsense_game_sounds_volume", ALWAYS, CORE_DEF, 0, "dualsense_hd_haptics", 0},
    // acts only while the bridge's own effects run (rh_fx_enable), which this host never starts
    {"xbox_reactive_triggers", NEVER, CORE_DEF, 0, NULL, 0},
    // On an Xbox pad it would scale the reactive triggers above; on a DualSense nothing pushes without Haptics+.
    {"trigger_strength", AS_TABLE, CORE_DEF, HD_DUALSENSE, "dualsense_hd_haptics", 0},
    // the same; it depends on trigger_strength, by RenHDrum's table
    {"trigger_sensitivity", AS_TABLE, CORE_DEF, HD_DUALSENSE, NULL, 0},
};
#define NCHOICES ((int)(sizeof CHOICES / sizeof *CHOICES))

static const HostChoice *choice_of(const char *key) {
    for (int i = 0; i < NCHOICES; i++)
        if (!strcmp(CHOICES[i].key, key)) return &CHOICES[i];
    return NULL;
}

static int source_of(const char *key) {
    HdOption o;
    for (int i = 0; g.s.at(g.s.ctx, i, &o); i++)
        if (!strcmp(o.key, key)) return i;
    return -1;
}

// Row k of the source's table with this host's choices applied (`requires` still an index of that table).
static int source_option(int k, HdOption *o) {
    if (!g.s.at(g.s.ctx, k, o)) return 0;
    const HostChoice *c = choice_of(o->key);
    if (!c) return 1;
    if (c->def != CORE_DEF) o->def = c->def;
    if (c->devices) o->devices &= c->devices;
    if (c->requires) o->requires = source_of(c->requires);
    return 1;
}

// A row is shown when it can have an effect here: no layer or audio of the game it needs, not replaced by a newer
// row, and of a family this host gives RenHDrum.
static int shown(const HdOption *o) {
    const HostChoice *c = choice_of(o->key);
    if ((c && c->show == NEVER) || !(o->devices & pad_map_hd_families())) return 0;
    return (c && c->show == ALWAYS) ||
           !(o->flags & (HD_OPT_NEEDS_GAME_LAYER | HD_OPT_NEEDS_GAME_AUDIO | HD_OPT_LEGACY));
}

// Our defaults into RenHDrum's store: at the first run and at the reset, all of them; at any other start only the held
// ones, never over what a player's file says.
static void host_defaults(int all) {
    for (int i = 0; i < NCHOICES; i++) {
        const HostChoice *c = &CHOICES[i];
        int v;
        if (c->def == CORE_DEF || !(all || c->held) || !g.s.get(g.s.ctx, c->key, &v) || v == c->def) continue;
        if (!g.s.set(g.s.ctx, c->key, c->def))
            rt_log("input: RenHDrum refused this game's default %s = %d", c->key, c->def);
    }
}

void pad_hd_page_start(const HdOptionsSource *s) {
    g.s = *s;
    g.n = 0, g.testing = 0;
    __atomic_store_n(&g.in_use, 0, __ATOMIC_RELEASE);
    plat_mutex_lock(&g.lock);
    g.nq = 0;
    plat_mutex_unlock(&g.lock);
    int total = s->count(s->ctx), hidden = 0;
    for (int i = 0; i < total; i++) {
        HdOption o;
        if (!source_option(i, &o)) break;
        if (!shown(&o)) {
            hidden++;
            continue;
        }
        if (g.n < MAX_OPTIONS) g.src[g.n++] = i;
    }
    host_defaults(s->fresh);
    __atomic_store_n(&g.up, 1, __ATOMIC_RELEASE);
    rt_log("input: HD rumble settings: %d shown, %d hidden", g.n, hidden);
}

static int up(void) { return __atomic_load_n(&g.up, __ATOMIC_ACQUIRE); }

void pad_hd_page_stop(void) {
    __atomic_store_n(&g.up, 0, __ATOMIC_RELEASE);
    g.testing = 0;
}

int pad_hd_page_count(void) { return up() ? g.n : 0; }

static int source_index(int i) { return up() && i >= 0 && i < g.n ? g.src[i] : -1; }

int pad_hd_page_option(int i, HdOption *out) {
    int k = source_index(i);
    if (k < 0 || !source_option(k, out)) return 0;
    int req = -1;   // the requirement as a shown index (-1 when it is none, or not shown)
    for (int j = 0; j < g.n && out->requires >= 0; j++)
        if (g.src[j] == out->requires) req = j;
    out->requires = req;
    return 1;
}

int pad_hd_page_index(const char *key) {
    for (int i = 0; i < pad_hd_page_count(); i++) {
        HdOption o;
        if (pad_hd_page_option(i, &o) && !strcmp(o.key, key)) return i;
    }
    return -1;
}

int pad_hd_page_get(int i, int *value) {
    HdOption o;
    return pad_hd_page_option(i, &o) && g.s.get(g.s.ctx, o.key, value);
}

static void queue(int kind, int option, int value) {
    plat_mutex_lock(&g.lock);
    if (g.nq < QUEUE) g.q[g.nq].kind = kind, g.q[g.nq].option = option, g.q[g.nq].value = value, g.nq++;
    plat_mutex_unlock(&g.lock);
}

void pad_hd_page_set(int i, int value) {
    if (source_index(i) >= 0) queue(REQ_SET, i, value);
}
void pad_hd_page_reset(void) {
    if (up()) queue(REQ_RESET, 0, 0);
}
int pad_hd_page_test(void) {
    if (!up() || !g.s.demo) return 0;
    queue(REQ_TEST, 0, 0);
    return 1;
}

void pad_hd_page_status(char *out, size_t cap) {
    if (up() && g.s.status) g.s.status(g.s.ctx, out, cap);
    else snprintf(out, cap, "%s", "");
}

int pad_hd_page_in_use(unsigned *device, int *link) {
    int packed = up() ? __atomic_load_n(&g.in_use, __ATOMIC_ACQUIRE) : 0;
    *device = (unsigned)(packed & 0xff), *link = packed >> 8;
    return *device != 0;
}

// The gamepads thread's view of the controller RenHDrum plays, packed for the menu's thread (a device pointer read
// there could be freed under it): its family's bit, and 1 USB / 2 Bluetooth << 8.
static void in_use_round(void) {
    const PadDevice *d = pad_hd_driven();
    int packed = 0;
    if (d) packed = (int)(pad_gamepad_family(d)->hd_rumble & 0xff) | (pad_gamepad_wired(d) ? HD_LINK_USB :
                                                                     HD_LINK_BLUETOOTH) << 8;
    __atomic_store_n(&g.in_use, packed, __ATOMIC_RELEASE);
}

uint32_t pad_hd_page_version(void) { return up() ? g.s.version : 0; }

// The test vibration: RenHDrum's own pattern, played through player 1's controller as the game's values are (RenHDrum
// when it plays that controller, its motors otherwise), until the pattern ends; then the console's neutral value.
static void test_round(uint64_t now) {
    PadVibration v[2];
    uint32_t t = (uint32_t)((now - g.test_ns) / 1000000u);
    int running = g.s.demo(g.s.ctx, t, &v[0], &v[1]);
    if (!running) v[0] = v[1] = (PadVibration){0, 160, 0, 320}, g.testing = 0;
    npad_player1_vibrate(v);
}

void pad_hd_page_pump(uint64_t now) {
    if (!up()) return;
    int n;
    plat_mutex_lock(&g.lock);
    __typeof__(g.q) q;
    memcpy(q, g.q, sizeof q);
    n = g.nq, g.nq = 0;
    plat_mutex_unlock(&g.lock);
    for (int k = 0; k < n; k++) {
        HdOption o;
        if (q[k].kind == REQ_SET && pad_hd_page_option(q[k].option, &o)) {
            int r = g.s.set(g.s.ctx, o.key, q[k].value);
            rt_log("input: RenHDrum's %s = %d (the menu)%s", o.key, q[k].value, r ? "" : ": refused by RenHDrum");
            pad_hd_recheck();   // an option can take the controller off RenHDrum's engines (DualSense: Standard)
        } else if (q[k].kind == REQ_RESET) {
            g.s.reset(g.s.ctx);
            host_defaults(1);
            rt_log("input: RenHDrum's options back to the recommended values (the menu)");
            pad_hd_recheck();
        } else if (q[k].kind == REQ_TEST) {
            if (g.s.test) g.s.test(g.s.ctx);
            g.testing = 1, g.test_ns = now;
            rt_log("input: the test vibration on player 1's controller (the menu)");
        }
    }
    if (g.testing) test_round(now);
    in_use_round();
}
