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

static int shown(const HdOption *o) {
    return strcmp(o->key, "enable_hd_rumble") && strcmp(o->key, "dualsense_hd_haptics") &&
           !(o->flags & (HD_OPT_NEEDS_GAME_LAYER | HD_OPT_NEEDS_GAME_AUDIO));
}

// Haptics+ adds synthesized trigger resistance and speaker output as one switch. The game supplies HD rumble.
static void game_haptics(void) {
    int plus = 0;
    if (g.s.get(g.s.ctx, "dualsense_hd_haptics", &plus) && plus && !g.s.set(g.s.ctx, "dualsense_hd_haptics", 0))
        rt_log("input: RenHDrum refused to disable its synthesized trigger effects");
}

void pad_hd_page_start(const HdOptionsSource *s) {
    g.s = *s;
    game_haptics();
    g.n = 0, g.testing = 0;
    __atomic_store_n(&g.in_use, 0, __ATOMIC_RELEASE);
    plat_mutex_lock(&g.lock);
    g.nq = 0;
    plat_mutex_unlock(&g.lock);
    int total = s->count(s->ctx), hidden = 0;
    for (int i = 0; i < total; i++) {
        HdOption o;
        if (!s->at(s->ctx, i, &o)) break;
        if (!shown(&o)) {
            hidden++;
            continue;
        }
        if (g.n < MAX_OPTIONS) g.src[g.n++] = i;
    }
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
    if (k < 0 || !g.s.at(g.s.ctx, k, out)) return 0;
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
            game_haptics();
            rt_log("input: RenHDrum's options back to its recommended values (the menu)");
            pad_hd_recheck();
        } else if (q[k].kind == REQ_TEST) {
            g.testing = 1, g.test_ns = now;
            rt_log("input: the test vibration on player 1's controller (the menu)");
        }
    }
    if (g.testing) test_round(now);
    in_use_round();
}
