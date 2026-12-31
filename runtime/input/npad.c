// The npads and the players on them. doc: docs/dev/reference/input.md#players
//
// What the console's hid does for an application, written from switchbrew's "HID services" (npad ids, styles,
// attributes, handles), this SDK's own readers of the shared memory (hid_shmem.c) and nxnative's notes on how games use
// these (docs/research/phase9-controls.md); no code copied. A controller that connects takes the lowest free npad among
// No1..No8 that the application supports, in a style it supports; one that goes away leaves its npad empty, and its
// style-set update event is signalled; DisconnectNpad turns a controller off until its next button press. Joy-Cons
// follow the npad's assignment mode: a pair is one JoyDual player; single assignment splits it, the left Joy-Con
// staying (JoyLeft) and the right one taking the lowest free npad (JoyRight); MergeSingleJoyAsDualJoy joins two
// single Joy-Cons again (input.md#joy-cons). The sampling thread asks every device for its state every 4 ms and writes
// each npad's lifos; the six-axis sensors the application started get a sample every 5 ms. With input-on-read
// the game's own read makes a round too (npad_read).
#include "npad.h"
#include "base/frame_link.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/cpu_account.h"
#include "base/log.h"
#include "base/result.h"
#include "dispatch.h"
#include "hid_shmem.h"
#include "hit_vibration.h"
#include "input.h"
#include "motion.h"
#include "pad_buttons.h"
#include "pad_dsu.h"
#include "platform/platform.h"
#include "vibration_note.h"

#define PERIOD_NS 4000000ull        // npad sampling (input.md#sampling: assumed, not measured on a Switch 2)
#define SIX_AXIS_NS 5000000ull      // six-axis sampling (nxnative: samples 5 ms apart; not measured here)
#define READ_SHARE_NS 500000ull     // reads this close to a round made for a read share it (input.md, as below)
#define READ_STEP_NS 2000000ull     // reads this close belong to one game step: they see the same presses
#define READ_HOLD_NS 20000000ull    // a press being read stays in the samples this long, or until the next step reads
#define READ_GAP_NS 100000000ull    // no read for this long: the game is not reading, no press is kept for it
#define GAME_VALUE_NS 250000000ull  // a value of the game's older than this no longer plays under a hit's pulse
#define MAX_DEVS 16

// NpadStyleTag bits and the style index of a handle (3 + bit)
enum { STYLE_FULLKEY = 1u << 0, STYLE_HANDHELD = 1u << 1, STYLE_JOYDUAL = 1u << 2, STYLE_JOYLEFT = 1u << 3,
       STYLE_JOYRIGHT = 1u << 4 };
#define JOY_STYLES (STYLE_JOYDUAL | STYLE_JOYLEFT | STYLE_JOYRIGHT)
// DeviceType bits (switchbrew): FullKey 0, JoyLeft 4, JoyRight 5
enum { DEVICE_FULLKEY = 1u << 0, DEVICE_JOYLEFT = 1u << 4, DEVICE_JOYRIGHT = 1u << 5 };
// NpadSystemProperties (switchbrew): charging 0..2 and powered 3..5 (JoyDual or FullKey, left, right), then
// IsAbxyButtonOriented 11, IsSlSrButtonOriented 12, IsPlusAvailable 13, IsMinusAvailable 14,
// IsDirectionalButtonsAvailable 15. What each style sets is input.md#what-each-controller-shows.
#define PROP_CHARGING(k) (1ull << (k))
#define PROP_POWERED(k) (1ull << (3 + (k)))
#define PROP_ABXY (1ull << 11)
#define PROP_SLSR (1ull << 12)
#define PROP_PLUS (1ull << 13)
#define PROP_MINUS (1ull << 14)
#define PROP_DPAD (1ull << 15)
#define BATTERY_FULL 4u
// The stick direction bits (NpadButton 16..23: left stick left, up, right, down; then the right stick's) are set past
// half of a stick's travel (an assumption: the console's threshold was not read; input.md#known-problems).
#define STICK_DIRECTION (PAD_STICK_MAX / 2)
// MergeSingleJoyAsDualJoy when the npads hold no pair of single Joy-Cons: this SDK's nn::hid::MergeSingleJoyAsDualJoy
// (sdk+0x64d890) returns quietly on 2202-0601 and 2202-0602 and aborts on any other failure, so those two are the
// console's "nothing to merge" answers; which of them each case gets was not read from the console's hid (2202-0601
// for any npad that is not one single Joy-Con, 2202-0602 for two of the same side, are assumed;
// input.md#known-problems).
#define R_HID_NOT_SINGLE_JOY R_HID(601)
#define R_HID_SAME_SIDE R_HID(602)
#define R_HID_INVALID_NPAD R_HID(709)

#define HALF_LEFT 1
#define HALF_RIGHT 2
#define HALF_BOTH 3

typedef struct {
    PadDevice *pad;
    NpadJoin how;
    int half;          // the device's Joy-Cons this entry stands for: both for a whole controller and a pair; a split
                       // pair is two entries of one device, a half each
    int stands_in;     // a whole controller that is a right Joy-Con now (stand_in)
    int npad;          // the npad index it is on (-1: none); a player-1 feeder is on 0 while it feeds
    int dropped;       // DisconnectNpad turned it off: it comes back at its next button press
    int pressed;       // identify a device while the menu holds its input
    int benched;       // the controller applet left it out
    int off;           // the device itself reports it is not connected
    int want;          // the npad a player option chose it for (-1: automatic)
    uint64_t sample_ns;   // frame-link only, host device sample returned on this round
    PadState last;     // its state at the last sample
    uint64_t vibrations;
} Dev;

// The presses of one npad between the game's reads (input-on-read): GetNpadState gives the newest sample only, so a tap
// that comes and goes between two reads is kept in the samples until a read has had it.
// doc: docs/dev/reference/input.md#a-sample-when-the-game-reads
typedef struct {
    uint64_t held;     // the buttons of the last round, as the devices gave them
    uint64_t kept;     // pressed since the last read: no read has had them
    uint64_t taken;    // what the step's reads have had: still shown, so a round between npad_read and the lifted
                       // reader's load, or another read of the same step, does not take them away
    uint64_t read_ns, step_ns;   // the last read; the first one of its step
    int reading;       // the game reads this npad (within READ_GAP_NS)
} Presses;

typedef struct {
    int dev[2];        // [0] its controller (-1: none); [1] a second single Joy-Con merged into it (-1: none)
    int single;        // the Joy-Con assignment mode is Single (0: Dual, the console's default)
    uint32_t style;    // the style it shows (0: none)
    NpadIdentity shown;
    int touched;       // it has had a controller: its lifos keep getting samples
    int own;           // its controller is a player's own, not a feeder (show): when it leaves, the feeders wait
    KObject *event;    // its style-set update event (made at the first AcquireNpadStyleSetUpdateEventHandle)
    uint64_t sampling;
    uint8_t six_on[6]; // the six-axis sensors the application started (hid_shmem_six_axis_lifo's lifos)
    Motion motion[6];
    uint64_t six_sampling[6], six_last_ns[6];
    Presses presses;
} Npad;

static struct {
    PlatMutex lock;    // everything below; taken before hid_shmem.c's and the kernel's; devices are called under it
    uint32_t styles;   // SetSupportedNpadStyleSet
    uint32_t ids[HID_NPADS];
    int nids, ids_set, active;
    Dev devs[MAX_DEVS];
    Npad np[HID_NPADS];
    int keep;          // the controller applet's maximum (0: none)
    uint64_t start_ns, rounds, next_six_ns;
    PlatThread *thread;
    volatile int stop;
    int ready;         // the npads start with no controller (dev -1)
    struct {
        NpadChoice kind;
        char id[PAD_ID_MAX];
        int seen;      // the chosen device has connected in this run: its npad is kept for it
    } choice[NPAD_CHOICE_PLAYERS];
    uint32_t generation;   // invalidates a pending move when a player changes
    int settled;       // npad_choices_settle ran
    int hand;          // 1 + the feeder of No1 used last (0: No1's own controller), for the look alone
    NpadLook look;     // player 1's controller as the button icons see it (look_update)
    uint32_t player_changes;   // atomic: counted up when the controller of one of No1..No8 changes (show)
    int applet_hold;       // atomic: a library applet is in front (npad_applet_hold)
    uint32_t told;     // the look's generation the observers were last called for
    struct {
        void (*fn)(void *ctx);
        void *ctx;
    } observers[NPAD_LOOK_OBSERVERS];
    int nobservers;
    InputFilter filter;   // the overlay menu's hold on the controllers (input_filter_set)
    void *filter_ctx;
    uint64_t withheld;   // samples the filter took from the game
    uint64_t round_ns, used_ns;   // the last round's time; the last round that found a controller in use
    int used;                     // used_ns holds such a round
    void (*ask)(void);            // atomic: npad_read_source
    uint64_t read_ns, reads, shared;   // the last round made for a read; how many; the reads that shared one
    uint64_t last_ns;             // the latest time a round or a read had (input-on-read)
    uint64_t session;             // the focus session of the last round (input-on-read)
} g = {.lock = PLAT_MUTEX_INIT};

static void lock(void) {
    plat_mutex_lock(&g.lock);
    if (!g.ready) {
        for (int i = 0; i < HID_NPADS; i++) g.np[i].dev[0] = g.np[i].dev[1] = -1;
        g.ready = 1;
    }
}

int hid_npad_index(uint32_t id) {   // GetInternalState's mapping (sdk+0x63f6bc)
    return id < 8 ? (int)id : id == 0x20 ? 8 : id == 0x10 ? 9 : -1;
}
uint32_t hid_npad_id(int i) { return i < 8 ? (uint32_t)i : i == 8 ? 0x20u : 0x10u; }

static const char *npad_name(int i) {
    static const char *const N[] = {"No1", "No2", "No3", "No4", "No5", "No6", "No7", "No8", "Handheld", "Other"};
    return i >= 0 && i < HID_NPADS ? N[i] : "none";
}

static int id_supported(uint32_t id) {
    for (int k = 0; k < g.nids; k++)
        if (g.ids[k] == id) return 1;
    return 0;
}

// ---- what an npad shows (g.lock held)
static int is_joy(const Dev *v) { return v->stands_in || v->pad->kind != PAD_KIND_FULL; }

// The game's motion mode takes one Joy-Con in the hand and no other controller. A gamepad that gives motion, from its
// own sensor or a DSU server, is a right Joy-Con there: the same buttons, its motion in the same frame. One without
// motion stays out, as on the console, and the controller applet says so.
// doc: docs/dev/reference/input.md#a-gamepad-as-a-joy-con
static void stand_in(Dev *v) {
    if (!v->pad || v->pad->kind != PAD_KIND_FULL) return;
    v->stands_in = !(g.styles & STYLE_FULLKEY) && g.styles & STYLE_JOYRIGHT && v->how == NPAD_JOIN_OWN &&
                   (v->pad->sensors > 0 || dsu_on());
    v->half = v->stands_in ? HALF_RIGHT : HALF_BOTH;
}

// The Joy-Cons on npad i (HALF_* bits), 0 for a whole controller or nothing.
static int npad_halves(const Npad *n) {
    int h = 0;
    for (int k = 0; k < 2; k++)
        if (n->dev[k] >= 0 && is_joy(&g.devs[n->dev[k]])) h |= g.devs[n->dev[k]].half;
    return h;
}

// The style npad i shows for what it holds: a whole controller FullKey, both Joy-Cons JoyDual, one Joy-Con JoyDual in
// the Dual assignment mode and JoyLeft or JoyRight in the Single one; 0 when the application supports none of it.
static uint32_t npad_style(const Npad *n) {
    if (n->dev[0] < 0) return 0;
    if (!is_joy(&g.devs[n->dev[0]])) return g.styles & STYLE_FULLKEY;
    int h = npad_halves(n);
    uint32_t s = h == HALF_BOTH || !n->single ? STYLE_JOYDUAL : h == HALF_LEFT ? STYLE_JOYLEFT : STYLE_JOYRIGHT;
    return g.styles & s;
}

// The entry holding npad i's left (side 0) or right (side 1) Joy-Con, or its whole controller; -1 none.
static int side_dev(const Npad *n, int side) {
    for (int k = 0; k < 2; k++) {
        int d = n->dev[k];
        if (d < 0) continue;
        const Dev *v = &g.devs[d];
        if (!is_joy(v) || v->half & (side ? HALF_RIGHT : HALF_LEFT)) return d;
    }
    return -1;
}
// Which motion reading of entry d is that side's Joy-Con's: a pair's right Joy-Con is the device's second sensor.
static int side_motion(const Dev *v, int side) { return v->pad->kind == PAD_KIND_JOY_PAIR && side ? 1 : 0; }

static int battery_of(const PadState *s) {
    return s->battery == PAD_BATTERY_UNKNOWN || s->battery > (int)BATTERY_FULL ? (int)BATTERY_FULL :
           s->battery < 0 ? 0 : s->battery;
}

// Npad i's fixed fields for what it holds (input.md#what-each-controller-shows).
static NpadIdentity identity(const Npad *n) {
    NpadIdentity id = {.style = n->style, .full_color = {2}, .joy_color = {2}};
    if (!n->style) return id;
    int l = side_dev(n, 0), r = side_dev(n, 1);
    if (n->style == STYLE_FULLKEY) {
        const Dev *v = &g.devs[n->dev[0]];
        id.device_type = DEVICE_FULLKEY;
        id.full_color[0] = 0, id.full_color[1] = v->pad->colors[0], id.full_color[2] = v->pad->colors[1];
        id.system_properties = PROP_ABXY | PROP_PLUS | PROP_MINUS | PROP_DPAD;
        if (v->last.charging) id.system_properties |= PROP_CHARGING(0);
        if (v->last.wired) id.system_properties |= PROP_POWERED(0);
        id.battery[0] = (uint32_t)battery_of(&v->last);
        return id;
    }
    id.joy_color[0] = 0;
    for (int side = 0; side < 2; side++) {
        int d = side ? r : l;
        if (d < 0) continue;
        const Dev *v = &g.devs[d];
        // a pair's right Joy-Con has the device's second colours; a single Joy-Con its first
        int c = v->pad->kind == PAD_KIND_JOY_PAIR && side ? 2 : 0;
        id.joy_color[1 + 2 * side] = v->pad->colors[c], id.joy_color[2 + 2 * side] = v->pad->colors[c + 1];
        id.device_type |= side ? DEVICE_JOYRIGHT : DEVICE_JOYLEFT;
        id.battery[1 + side] = (uint32_t)battery_of(&v->last);
        if (v->last.charging) id.system_properties |= PROP_CHARGING(1 + side);
        if (v->last.wired) id.system_properties |= PROP_POWERED(1 + side);
    }
    if (n->style == STYLE_JOYDUAL) {
        id.system_properties |= PROP_ABXY | PROP_DPAD;
        if (l >= 0) id.system_properties |= PROP_MINUS;
        if (r >= 0) id.system_properties |= PROP_PLUS;
        // the dual fields: the left Joy-Con's battery, charging or powered when either is (an assumption; input.md
        // #known-problems)
        id.battery[0] = id.battery[l >= 0 ? 1 : 2];
        if (id.system_properties & (PROP_CHARGING(1) | PROP_CHARGING(2))) id.system_properties |= PROP_CHARGING(0);
        if (id.system_properties & (PROP_POWERED(1) | PROP_POWERED(2))) id.system_properties |= PROP_POWERED(0);
    } else {   // one Joy-Con held sideways: its rail buttons are its shoulders
        id.system_properties |= PROP_SLSR | (n->style == STYLE_JOYLEFT ? PROP_MINUS | PROP_DPAD : PROP_PLUS);
    }
    return id;
}

// Npad i's attributes for a sample: connected, and which Joy-Cons it holds and whether they report by cable.
static uint32_t attributes(const Npad *n) {
    if (!n->style) return 0;
    uint32_t a = NPAD_ATTR_CONNECTED;
    if (n->style == STYLE_FULLKEY) return a | (g.devs[n->dev[0]].last.wired ? NPAD_ATTR_WIRED : 0);
    int l = side_dev(n, 0), r = side_dev(n, 1);
    if (l >= 0) a |= NPAD_ATTR_LEFT_CONNECTED | (g.devs[l].last.wired ? NPAD_ATTR_LEFT_WIRED : 0);
    if (r >= 0) a |= NPAD_ATTR_RIGHT_CONNECTED | (g.devs[r].last.wired ? NPAD_ATTR_RIGHT_WIRED : 0);
    return a;
}

static void write_identity(int i) {
    Npad *n = &g.np[i];
    if (!n->touched) return;   // never had a controller: the format's fields stay
    NpadIdentity id = identity(n);
    if (!memcmp(&id, &n->shown, sizeof id)) return;
    n->shown = id;
    hid_shmem_npad_identity(i, &id);
}

// The player numbers the console lights: 1..8 for a controller on No1..No8, 0 for one on none.
static void light_players(void) {
    for (int d = 0; d < MAX_DEVS; d++) {
        Dev *v = &g.devs[d];
        if (!v->pad || !v->pad->set_player) continue;
        int player = 0;
        for (int e = 0; e < MAX_DEVS; e++)   // a split pair is one device: the lower of its two players
            if (g.devs[e].pad == v->pad && g.devs[e].npad >= 0 && g.devs[e].npad < PLAYER_NPADS &&
                (!player || g.devs[e].npad + 1 < player))
                player = g.devs[e].npad + 1;
        v->pad->set_player(v->pad, player);
    }
}

// The device feeds No1, which has a controller of its own.
static int feeds_no1(int d) {
    const Dev *v = &g.devs[d];
    return v->pad && v->how == NPAD_JOIN_PLAYER1 && v->npad == 0 && !v->off && g.np[0].style && g.np[0].dev[0] != d;
}

// Player 1's look (the controller in player 1's hands: npad No1's, or the feeder used last; its family, the Joy-Con it
// stands for, held sideways), its generation counted up when it changed; the sampling round tells the observers. Under
// the lock. doc: docs/dev/reference/input.md#for-button-icons
static int same_text(const char *a, const char *b) { return a == b || (a && b && !strcmp(a, b)); }
static void look_update(void) {
    const Npad *n = &g.np[0];
    const Dev *v = n->style ? &g.devs[n->dev[0]] : NULL;
    if (g.hand && feeds_no1(g.hand - 1)) v = &g.devs[g.hand - 1];
    NpadLook now = {.family = v ? v->pad->family : NULL,
                    .half = v && !v->stands_in && is_joy(v) && v->half != HALF_BOTH ? v->half : 0,
                    .sideways = v && is_joy(v) && !v->stands_in && (n->style & (STYLE_JOYLEFT | STYLE_JOYRIGHT)) != 0};
    if (same_text(now.family, g.look.family) && now.half == g.look.half && now.sideways == g.look.sideways) return;
    now.generation = g.look.generation + 1;
    g.look = now;
}

// Npad i now holds dev0 and dev1: its style and identity are written and, when what it shows changed (another
// controller, none, another style), its style-set update event is signalled, as a disconnection and a connection are.
static void show(int i, int dev0, int dev1) {
    Npad *n = &g.np[i];
    int was0 = n->dev[0], was1 = n->dev[1];
    uint32_t was = n->style;
    n->dev[0] = dev0, n->dev[1] = dev0 >= 0 ? dev1 : -1;
    n->style = npad_style(n);
    n->own = dev0 >= 0 && g.devs[dev0].how == NPAD_JOIN_OWN;
    if (i == 0 && was0 != dev0) g.hand = 0;   // a controller that connects is the one in the player's hands
    if (i == 0) look_update();
    if (n->style) {
        n->touched = 1;
        if (was != n->style || was0 != n->dev[0] || was1 != n->dev[1])
            for (int k = 0; k < 6; k++) motion_reset(&n->motion[k]);
    }
    write_identity(i);
    if (was == n->style && was0 == n->dev[0] && was1 == n->dev[1]) return;
    if (i < INPUT_PLAYERS) g.generation++;
    if (i < PLAYER_NPADS) __atomic_add_fetch(&g.player_changes, 1, __ATOMIC_RELEASE);
    n->presses = (Presses){0};   // another controller's presses are not this one's
    if (n->event) kern_event_signal(n->event);
    if (!n->style) {
        rt_log("hid: npad %s: no controller", npad_name(i));
        return;
    }
    static const char *const STYLE[] = {"FullKey", "Handheld", "JoyDual", "JoyLeft", "JoyRight"};
    int s = __builtin_ctz(n->style);
    rt_log("hid: npad %s: %s%s%s (%s)", npad_name(i), g.devs[n->dev[0]].pad->name, n->dev[1] >= 0 ? " + " : "",
           n->dev[1] >= 0 ? g.devs[n->dev[1]].pad->name : "", s < 5 ? STYLE[s] : "?");
}

// Npad i is not for automatic controllers: its player option says none, or names a device that is connected or has
// connected in this run (before the start's devices are found, any device named).
static int kept(int i) {
    if (i >= NPAD_CHOICE_PLAYERS) return 0;
    return g.choice[i].kind == NPAD_CHOICE_NONE ||
           (g.choice[i].kind == NPAD_CHOICE_DEVICE && (!g.settled || g.choice[i].seen));
}

// Npad i can take a controller that has none: it holds none, or only a feeder of player 1
static int takes(int on[][2], int i) { return on[i][0] < 0 || g.devs[on[i][0]].how == NPAD_JOIN_PLAYER1; }

static int usable(const Dev *d) {
    return d->pad && !d->off && !d->dropped && g.active &&
           (g.styles & (is_joy(d) ? JOY_STYLES : STYLE_FULLKEY));
}

// Who is on which npad now: controllers on npads the application no longer supports leave them; then a controller a
// player option chose takes its npad when free (and supported; else it waits, as players past the supported ids do);
// each other controller with no npad takes the lowest free supported one of No1..No8 that no option keeps, in the
// order the controllers came; a player-1 feeder is No1's controller while No1 has no other.
static void reassign(void) {
    for (int d = 0; d < MAX_DEVS; d++) stand_in(&g.devs[d]);
    int on[HID_NPADS][2];
    for (int i = 0; i < HID_NPADS; i++) on[i][0] = g.np[i].dev[0], on[i][1] = g.np[i].dev[1];
    for (int i = 0; i < HID_NPADS; i++)
        for (int k = 0; k < 2; k++) {
            int d = on[i][k];
            if (d < 0) continue;
            Dev *v = &g.devs[d];
            if (!usable(v) || v->benched || !id_supported(hid_npad_id(i)) || v->npad != i) on[i][k] = -1;
        }
    for (int i = 0; i < HID_NPADS; i++)   // a merged Joy-Con whose partner left keeps the npad alone
        if (on[i][0] < 0) on[i][0] = on[i][1], on[i][1] = -1;
    for (int d = 0; d < MAX_DEVS; d++) {   // forget the npads they lost
        Dev *v = &g.devs[d];
        if (v->pad && v->npad >= 0 && on[v->npad][0] != d && on[v->npad][1] != d) v->npad = -1;
    }
    for (int pass = 0; pass < 2; pass++)   // the chosen controllers first, then the automatic ones
        for (int d = 0; d < MAX_DEVS; d++) {
            Dev *v = &g.devs[d];
            if (!usable(v) || v->benched || v->how != NPAD_JOIN_OWN || v->npad >= 0 || (v->want >= 0) == pass) continue;
            int to = -1;
            if (v->want >= 0) {
                if (!id_supported(hid_npad_id(v->want))) continue;   // its player is not one the game has now
                if (takes(on, v->want)) to = v->want;
            }
            for (int i = 0; to < 0 && i < PLAYER_NPADS; i++)
                if (takes(on, i) && id_supported(hid_npad_id(i)) && !kept(i)) to = i;
            if (to < 0) continue;
            if (v->want >= 0 && to != v->want)   // its npad went to another while it was away at the start
                rt_log("hid: %s is player %d's controller, but %s holds npad %s: it takes %s", v->pad->name,
                       v->want + 1, g.devs[on[v->want][0]].pad->name, npad_name(v->want), npad_name(to));
            if (on[to][0] >= 0) g.devs[on[to][0]].npad = -1;   // a feeder gives No1 up and goes on feeding it
            on[to][0] = d, on[to][1] = -1, v->npad = to;
        }
    // No1's own controller left and none took its place: the feeders wait for a key (as DisconnectNpad leaves them), so
    // No1 shows no controller and the game asks for one as on the console, where the keyboard does not exist; taking
    // No1 at once hid the disconnection and the game never opened its controller applet (owner's run, 2026-12-10).
    // doc: docs/dev/reference/input.md#players
    if (g.np[0].own && on[0][0] < 0 && id_supported(hid_npad_id(0)))
        for (int d = 0; d < MAX_DEVS; d++) {
            Dev *v = &g.devs[d];
            if (!v->pad || v->how != NPAD_JOIN_PLAYER1 || v->dropped) continue;
            v->dropped = 1;
            rt_log("hid: %s is player 1 again at its next key: No1's controller left", v->pad->name);
        }
    for (int d = 0; d < MAX_DEVS; d++) {   // feeders: on No1 while it is supported and an option does not keep it empty
        Dev *v = &g.devs[d];
        if (!v->pad || v->how != NPAD_JOIN_PLAYER1) continue;
        v->npad = usable(v) && id_supported(hid_npad_id(0)) && g.choice[0].kind != NPAD_CHOICE_NONE ? 0 : -1;
        if (v->npad == 0 && on[0][0] < 0) on[0][0] = d;
    }
    for (int i = 0; i < HID_NPADS; i++) show(i, on[i][0], on[i][1]);
    light_players();
}

// The lowest free supported npad of No1..No8 for a Joy-Con split off another npad; -1 none.
static int free_npad(void) {
    for (int i = 0; i < PLAYER_NPADS; i++)
        if (g.np[i].dev[0] < 0 && id_supported(hid_npad_id(i))) return i;
    return -1;
}

// ---- what the application sets
void hid_npad_set_styles(uint32_t styles) {
    lock();
    g.styles = styles;
    reassign();
    plat_mutex_unlock(&g.lock);
}
uint32_t hid_npad_styles(void) { return __atomic_load_n(&g.styles, __ATOMIC_RELAXED); }

void hid_npad_set_ids(const uint32_t *ids, int n) {
    lock();
    g.nids = n < HID_NPADS ? n : HID_NPADS;
    memcpy(g.ids, ids, (size_t)g.nids * 4);
    g.ids_set = 1;
    if (g.keep) {   // setting the ids again counts every left-out player again (nxnative's notes)
        g.keep = 0;
        for (int d = 0; d < MAX_DEVS; d++) g.devs[d].benched = 0;
    }
    reassign();
    plat_mutex_unlock(&g.lock);
}

void hid_npad_activate(void) {
    lock();
    g.active = 1;
    reassign();
    plat_mutex_unlock(&g.lock);
}

uint32_t hid_npad_style(uint32_t id) {
    int i = hid_npad_index(id);
    if (i < 0) return 0;
    lock();
    uint32_t s = g.np[i].style;
    plat_mutex_unlock(&g.lock);
    return s;
}

KObject *hid_npad_style_event(uint32_t id) {
    int i = hid_npad_index(id);
    if (i < 0) return NULL;
    lock();
    if (!g.np[i].event) g.np[i].event = kern_event_new(0);
    KObject *r = kern_event_readable(g.np[i].event);
    plat_mutex_unlock(&g.lock);
    return r;
}

int hid_npad_disconnect(uint32_t id) {
    int i = hid_npad_index(id), had = 0;
    if (i < 0) return 0;
    lock();
    for (int d = 0; d < MAX_DEVS; d++)
        if (g.devs[d].pad && g.devs[d].npad == i) g.devs[d].dropped = 1, had = 1;
    if (had) reassign();
    plat_mutex_unlock(&g.lock);
    rt_log("hid: DisconnectNpad(%s): %s", npad_name(i), had ? "its controller is off until a button is pressed" :
                                                              "no controller on it");
    return had;
}

uint32_t hid_npad_swap(uint32_t a, uint32_t b) {
    int i = hid_npad_index(a), j = hid_npad_index(b);
    if (i < 0 || j < 0) return R_HID_INVALID_NPAD;
    lock();
    int di[2] = {g.np[i].dev[0], g.np[i].dev[1]}, dj[2] = {g.np[j].dev[0], g.np[j].dev[1]};
    if (i != j && (di[0] >= 0 || dj[0] >= 0)) {   // each npad's controller changes: show() signals both events
        rt_log("hid: SwapNpadAssignment(%s, %s)", npad_name(i), npad_name(j));
        for (int k = 0; k < 2; k++) {
            if (di[k] >= 0) g.devs[di[k]].npad = j;
            if (dj[k] >= 0) g.devs[dj[k]].npad = i;
        }
        show(i, dj[0], dj[1]), show(j, di[0], di[1]);
        light_players();
    }
    plat_mutex_unlock(&g.lock);
    return 0;
}

// The single Joy-Con on npad i (the side, HALF_LEFT or HALF_RIGHT, of its only entry); 0 when it holds anything else.
static int single_joy(int i) {
    const Npad *n = &g.np[i];
    if (n->dev[0] < 0 || n->dev[1] >= 0 || !is_joy(&g.devs[n->dev[0]])) return 0;
    int h = g.devs[n->dev[0]].half;
    return h == HALF_BOTH ? 0 : h;
}

// A scan can remove a pad before the sampler sees it disconnect. Clear the menu's held direction
// and shortcut history before the next device can reuse this slot.
// doc: docs/dev/reference/input.md#the-menus-hold
static void filter_disconnect(int slot) {
    Dev *v = &g.devs[slot];
    if (g.filter && !v->off) {
        InputSample gone = {.family = v->pad->family, .slot = slot};
        g.filter(g.filter_ctx, &gone);
    }
}

uint32_t hid_npad_merge(uint32_t a, uint32_t b) {
    int i = hid_npad_index(a), j = hid_npad_index(b);
    if (i < 0 || j < 0) return R_HID_INVALID_NPAD;
    lock();
    int si = single_joy(i), sj = single_joy(j);
    uint32_t r = 0;
    if (g.np[i].dev[0] < 0 && g.np[j].dev[0] < 0) {
        r = 0;   // two empty npads: nothing to merge (an assumption, as above)
    } else if (i == j || !si || !sj) {
        r = R_HID_NOT_SINGLE_JOY;
    } else if (si == sj) {
        r = R_HID_SAME_SIDE;
    } else {
        int di = g.np[i].dev[0], dj = g.np[j].dev[0];
        rt_log("hid: MergeSingleJoyAsDualJoy(%s, %s)", npad_name(i), npad_name(j));
        g.np[i].single = 0;
        if (g.devs[di].pad == g.devs[dj].pad) {   // the two halves of one pair: one entry again
            g.devs[di].half = HALF_BOTH;
            filter_disconnect(dj);
            g.devs[dj] = (Dev){.npad = -1};
            show(j, -1, -1), show(i, di, -1);
        } else {
            g.devs[dj].npad = i;
            show(j, -1, -1);
            show(i, si == HALF_LEFT ? di : dj, si == HALF_LEFT ? dj : di);
        }
        light_players();
    }
    plat_mutex_unlock(&g.lock);
    return r;
}

int hid_npad_joy_single(uint32_t id, int keep_right, uint32_t *moved_to) {
    int i = hid_npad_index(id), moved = -1;
    if (i < 0) return 0;
    lock();
    Npad *n = &g.np[i];
    n->single = 1;
    int d0 = n->dev[0], d1 = n->dev[1], keep = keep_right ? HALF_RIGHT : HALF_LEFT;
    if (d0 >= 0 && is_joy(&g.devs[d0]) && (g.devs[d0].half == HALF_BOTH || d1 >= 0)) {
        int stay = -1, go = -1;
        if (d1 >= 0) {   // two single Joy-Cons merged here: the other side's leaves
            stay = g.devs[d0].half == keep ? d0 : d1, go = stay == d0 ? d1 : d0;
        } else {         // a pair: split into two entries of the one device
            int e = 0;
            while (e < MAX_DEVS && g.devs[e].pad) e++;
            if (e < MAX_DEVS) {
                // npad_tick samples the first entry only. A lower free slot takes over the menu input.
                if (e < d0) filter_disconnect(d0);
                g.devs[e] = g.devs[d0];
                g.devs[d0].half = keep, g.devs[e].half = HALF_BOTH & ~keep, g.devs[e].npad = -1;
                g.devs[e].want = -1;   // the half that moves is the device's second player
                stay = d0, go = e;
            }
        }
        if (stay >= 0) {
            moved = free_npad();
            g.devs[go].npad = moved;
            show(i, stay, -1);
            if (moved >= 0) g.np[moved].single = 1, show(moved, go, -1);   // held sideways there too
            rt_log("hid: SetNpadJoyAssignmentModeSingle(%s): the %s Joy-Con stays, the other %s", npad_name(i),
                   keep_right ? "right" : "left", moved >= 0 ? npad_name(moved) : "waits for a free npad");
            light_players();
        }
    } else {
        show(i, n->dev[0], n->dev[1]);   // a single Joy-Con turns sideways (JoyLeft, JoyRight)
    }
    plat_mutex_unlock(&g.lock);
    if (moved >= 0 && moved_to) *moved_to = hid_npad_id(moved);
    return moved >= 0;
}

void hid_npad_joy_dual(uint32_t id) {
    int i = hid_npad_index(id);
    if (i < 0) return;
    lock();
    g.np[i].single = 0;
    show(i, g.np[i].dev[0], g.np[i].dev[1]);
    plat_mutex_unlock(&g.lock);
}

// ---- six-axis sensors and vibration
static int handle_npad(uint32_t h) { return hid_npad_index((h >> 8) & 0xff); }

void hid_npad_six_axis(uint32_t h, int started) {
    int i = handle_npad(h), lifo = hid_shmem_six_axis_lifo(h & 0xff, (h >> 16) & 0xff);
    if (i < 0 || lifo < 0) return;
    lock();
    if (!g.np[i].six_on[lifo] && started) motion_reset(&g.np[i].motion[lifo]);
    g.np[i].six_on[lifo] = (uint8_t)(started != 0);
    plat_mutex_unlock(&g.lock);
}

static const PadVibration NEUTRAL = {0, 160, 0, 320};
static int g_vibration = -1;   // atomic: npad's copy of the vibration setting; -1 before hid_npad_settings
static uint64_t g_vib_off;     // atomic: vibration values the game sent that the setting held back

// Turned off: no value reaches a controller from now on, and each controller is given the console's neutral value on
// both sides, so one that was vibrating stops now (its motors at hid's next round, RenHDrum's at once) rather than
// when its last value would have run out (RenHDrum 0.7.2's checklist, item 3: off stops both kinds).
static void on_vibration(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int on = strtoll(value, NULL, 0) != 0;
    if (__atomic_exchange_n(&g_vibration, on, __ATOMIC_RELAXED) == on) return;
    rt_log("hid: vibration %s (the setting); so far %llu vibration values held back", on ? "on" : "off",
           (unsigned long long)__atomic_load_n(&g_vib_off, __ATOMIC_RELAXED));
    if (on) return;
    lock();
    for (int d = 0; d < MAX_DEVS; d++) {
        PadDevice *p = g.devs[d].pad;
        int first = 1;   // a split pair is two entries of one device: once
        for (int e = 0; e < d && first; e++) first = g.devs[e].pad != p;
        if (p && p->vibrate && first) p->vibrate(p, 0, &NEUTRAL), p->vibrate(p, 1, &NEUTRAL);
    }
    plat_mutex_unlock(&g.lock);
}

void hid_npad_settings(void) {
    cfg_watch("vibration", on_vibration, NULL);
    __atomic_store_n(&g_vibration, cfg_bool("vibration"), __ATOMIC_RELAXED);
    __atomic_store_n(&npad_on_read, cfg_bool("input-on-read"), __ATOMIC_RELEASE);
}

int hid_npad_vibration_on(void) {
    int on = __atomic_load_n(&g_vibration, __ATOMIC_RELAXED);
    return on < 0 ? cfg_bool("vibration") : on;   // a test that runs npad without the run's start
}

// ---- the hits' own pulses over the game's values (hit_vibration.h), under the lock. Their clock is the rounds'
// (round_ns): a value the game sends between two rounds takes the pulse as the last round had it, at most 4 ms old.
// doc: docs/dev/reference/input.md#hit-vibration
static struct {
    struct { PadVibration v; uint64_t ns; int sent; } game[HIT_PLAYERS][2];   // the game's last value for each side
} g_hit;

static int plays(const Npad *n, int side) {   // the device that side's values go to, -1 none
    int d = n->style ? side_dev(n, side) : -1;
    return d >= 0 && g.devs[d].pad->vibrate ? d : -1;
}

// The npad's two sides as they are now: the game's recent value, with the pulse over it.
static void hit_play(int i, const PadVibration *pulse) {
    const Npad *n = &g.np[i];
    for (int side = 0; side < 2; side++) {
        if ((n->style == STYLE_JOYLEFT && side) || (n->style == STYLE_JOYRIGHT && !side)) continue;
        int d = plays(n, side);
        if (d < 0) continue;
        int fresh = g_hit.game[i][side].sent && g.round_ns - g_hit.game[i][side].ns < GAME_VALUE_NS;
        PadVibration v = fresh ? g_hit.game[i][side].v : NEUTRAL;
        hit_vibration_mix(&v, pulse);
        g.devs[d].pad->vibrate(g.devs[d].pad, side, &v);
    }
}

// The match's events since the last call: each starts its pulse, on the controller at once.
static void hits_take(void) {
    MatchEvent e;
    HitPulse p;
    PadVibration now;
    while (match_events_next(MATCH_READER_VIBRATION, &e)) {
        if (!hid_npad_vibration_on() || !hit_vibration_pulse_for(&e, &p) || !g.np[e.npad].style) continue;
        const PadDevice *d = g.devs[g.np[e.npad].dev[0]].pad;
        PadVibLaw law = d->vib_law ? d->vib_law(d) : PAD_LAW_LINEAR;
        hit_vibration_strike(e.npad, &p, law, g.round_ns);
        hit_vibration_say(&e, &p, law);
        hit_vibration_now(e.npad, g.round_ns, &now);
        hit_play(e.npad, &now);
        match_events_delivered(&e, plat_now_ns() - e.ns);
    }
}

static void hits_round(void) {
    hits_take();
    for (int i = 0; i < HIT_PLAYERS; i++) {
        PadVibration now;
        if (!hit_vibration_active(i)) continue;
        if (!hit_vibration_now(i, g.round_ns, &now)) hit_vibration_end(i);   // once more: what the game's value is
        if (hid_npad_vibration_on()) hit_play(i, &now);
    }
}

int hid_npad_vibrate(uint32_t h, const PadVibration *v) {
    int i = handle_npad(h), style_index = (int)(h & 0xff), side = (int)((h >> 16) & 0xff), played = 0;
    if (i < 0 || side > 1 || style_index < 3 || style_index > 7) return 0;
    if (!hid_npad_vibration_on()) return __atomic_add_fetch(&g_vib_off, 1, __ATOMIC_RELAXED), 0;
    lock();
    Npad *n = &g.np[i];
    if (n->style && n->style == 1u << (style_index - 3)) {   // a handle of the style the npad shows
        if (n->style == STYLE_JOYLEFT) side = 0;
        if (n->style == STYLE_JOYRIGHT) side = 1;
        int d = side_dev(n, side);
        if (d >= 0 && g.devs[d].pad->vibrate) {
            PadVibration mixed = *v, pulse;
            if (i < HIT_PLAYERS) {
                g_hit.game[i][side].v = *v, g_hit.game[i][side].ns = g.round_ns, g_hit.game[i][side].sent = 1;
                hits_take();
                if (hit_vibration_now(i, g.round_ns, &pulse)) hit_vibration_mix(&mixed, &pulse);
            }
            g.devs[d].pad->vibrate(g.devs[d].pad, side, &mixed);
            g.devs[d].vibrations++;
            vibration_note(i, side, v);
            played = 1;
        }
    }
    plat_mutex_unlock(&g.lock);
    return played;
}

// A value for each side of player 1's controller (the test vibration of HD rumble's page): what the game's values for
// No1 would reach, held back like them when the vibration setting is off.
void npad_player1_vibrate(const PadVibration v[2]) {
    if (!hid_npad_vibration_on()) return;
    lock();
    const Npad *n = &g.np[0];
    for (int k = 0; k < 2 && n->style; k++) {
        int d = n->dev[k];
        if (d >= 0 && g.devs[d].pad->vibrate) g.devs[d].pad->vibrate(g.devs[d].pad, 0, &v[0]),
                                              g.devs[d].pad->vibrate(g.devs[d].pad, 1, &v[1]);
    }
    plat_mutex_unlock(&g.lock);
}

// ---- players
int hid_npad_players(uint32_t *ids, int cap) {
    int n = 0;
    lock();
    for (int i = 0; i < PLAYER_NPADS; i++)
        if (g.np[i].style && n < cap) ids[n++] = hid_npad_id(i);
    plat_mutex_unlock(&g.lock);
    return n;
}

void hid_npad_keep_players(int max) {
    lock();
    g.keep = max;
    for (int d = 0; d < MAX_DEVS; d++) g.devs[d].benched = 0;
    reassign();
    if (max > 0) {
        int seen = 0;
        for (int i = 0; i < PLAYER_NPADS; i++) {
            if (g.np[i].dev[0] < 0 || ++seen <= max) continue;
            for (int k = 0; k < 2; k++) {
                int d = g.np[i].dev[k];
                if (d < 0) continue;
                g.devs[d].benched = 1;
                rt_log("hid: the controller applet left out %s (%s)%s", npad_name(i), g.devs[d].pad->name,
                       max == 1 ? ": it feeds player 1" : "");
            }
        }
        reassign();
    }
    plat_mutex_unlock(&g.lock);
}

void npad_applet_hold(int on) {
    if (__atomic_exchange_n(&g.applet_hold, on != 0, __ATOMIC_RELAXED) != (on != 0))
        rt_log("hid: %s", on ? "a library applet is in front: the game reads no controller" :
                               "the library applet is gone: the game reads the controllers again");
}

void npad_players_now(int max, NpadPlayersNow *out) {
    memset(out, 0, sizeof *out);
    lock();
    for (int i = 0; i < PLAYER_NPADS; i++) {
        if (!g.np[i].style) continue;
        out->present |= 1u << i;
        out->family[i] = g.devs[g.np[i].dev[0]].pad->family;
        if (i < max && !out->count++) out->first = hid_npad_id(i);
    }
    for (int d = 0; d < MAX_DEVS; d++)
        if (g.devs[d].pad && !g.devs[d].off) out->buttons |= g.devs[d].last.buttons;
    plat_mutex_unlock(&g.lock);
}

int hid_npad_waiting(void) {
    int n = 0;
    lock();
    for (int d = 0; d < MAX_DEVS; d++) {
        Dev *v = &g.devs[d];
        if (v->pad && !v->off && !v->dropped && v->how == NPAD_JOIN_OWN && v->npad < 0) n++;
    }
    plat_mutex_unlock(&g.lock);
    return n;
}

// ---- devices
void npad_device_add(PadDevice *p, NpadJoin how) {
    lock();
    int d = 0;
    while (d < MAX_DEVS && g.devs[d].pad) d++;
    if (d == MAX_DEVS) {
        plat_mutex_unlock(&g.lock);
        rt_say("hid: %s is not used: %d controllers are already connected", p->name, MAX_DEVS);
        return;
    }
    int half = p->kind == PAD_KIND_JOY_LEFT ? HALF_LEFT : p->kind == PAD_KIND_JOY_RIGHT ? HALF_RIGHT : HALF_BOTH;
    int want = -1;
    for (int k = 0; k < NPAD_CHOICE_PLAYERS && p->id[0]; k++)
        if (g.choice[k].kind == NPAD_CHOICE_DEVICE && !strcmp(g.choice[k].id, p->id)) want = k, g.choice[k].seen = 1;
    g.devs[d] = (Dev){.pad = p, .how = how, .half = half, .npad = -1, .want = want,
                      .last = {.connected = 1, .battery = PAD_BATTERY_UNKNOWN}};
    rt_log("hid: %s [%s] connected%s", p->name, p->id[0] ? p->id : "no identity",
           how == NPAD_JOIN_PLAYER1 ? " (feeds player 1)" : want >= 0 ? " (chosen for this player)" : "");
    if (want >= 0) rt_log("hid: %s is player %d's controller (option player%d)", p->name, want + 1, want + 1);
    reassign();
    plat_mutex_unlock(&g.lock);
}

void npad_device_remove(PadDevice *p) {
    lock();
    int any = 0;
    for (int d = 0; d < MAX_DEVS; d++)
        if (g.devs[d].pad == p) {
            if (!any) rt_log("hid: %s disconnected", p->name);
            any = 1;
            filter_disconnect(d);
            g.devs[d] = (Dev){.npad = -1};   // reassign() empties its npad: the style event is signalled
        }
    reassign();
    if (p->set_player) p->set_player(p, 0);
    plat_mutex_unlock(&g.lock);
}

// doc: docs/dev/reference/input.md#session-order
// Under the sampling lock. A feeder belongs to No1. Split/merged Joy-Cons and applet assignments
// belong to the game's pairing flow. Never overwrite a reservation whose owner is away.
static int movable(int i) {
    const Npad *n = &g.np[i];
    if (!g.active || !id_supported(hid_npad_id(i)) || __atomic_load_n(&g.applet_hold, __ATOMIC_RELAXED) ||
        (g.keep && i >= g.keep) || n->dev[1] >= 0 || g.choice[i].kind == NPAD_CHOICE_NONE) return 0;
    if (n->dev[0] < 0) return g.choice[i].kind == NPAD_CHOICE_AUTO;
    const Dev *v = &g.devs[n->dev[0]];
    return n->style && v->how == NPAD_JOIN_OWN && v->half == HALF_BOTH && usable(v) &&
           (v->want == i || (v->want < 0 && g.choice[i].kind == NPAD_CHOICE_AUTO));
}

void input_seats(InputSeats *out) {
    lock();
    *out = (InputSeats){.generation = g.generation};
    for (int i = 0; i < INPUT_PLAYERS; i++) {
        InputSeat *s = &out->seat[i];
        s->movable = movable(i);
        if (!g.np[i].style) continue;
        const Dev *v = &g.devs[g.np[i].dev[0]];
        int other = g.np[i].dev[1];
        s->occupied = 1;
        s->pressed = v->pressed || (other >= 0 && g.devs[other].pressed);
        snprintf(s->name, sizeof s->name, "%s%s%s", v->pad->name, other >= 0 ? " + " : "",
                 other >= 0 ? g.devs[other].pad->name : "");
    }
    plat_mutex_unlock(&g.lock);
}

// Change the in-memory choice only. A reconnect with the same identity returns to the new seat.
static void seat_device(int i, int d) {
    memset(&g.choice[i], 0, sizeof g.choice[i]);
    if (d < 0) return;
    Dev *v = &g.devs[d];
    PadDevice *pad = v->pad;
    if (pad->vibrate) pad->vibrate(pad, 0, &NEUTRAL), pad->vibrate(pad, 1, &NEUTRAL);
    v->npad = i;
    v->want = pad->id[0] ? i : -1;
    if (v->want >= 0) {
        g.choice[i].kind = NPAD_CHOICE_DEVICE;
        g.choice[i].seen = 1;
        snprintf(g.choice[i].id, sizeof g.choice[i].id, "%s", pad->id);
    }
}

int input_move(int from, int to, uint32_t generation) {
    if (from < 0 || from >= INPUT_PLAYERS || to < 0 || to >= INPUT_PLAYERS || from == to) return 0;
    lock();
    int a = g.np[from].dev[0], b = g.np[to].dev[0];
    int ok = generation == g.generation && a >= 0 && movable(from) && movable(to);
    if (ok) {
        rt_log("hid: session order %s -> %s (%s)", npad_name(from), npad_name(to), b < 0 ? "move" : "swap");
        seat_device(from, b);
        seat_device(to, a);
        show(from, b, -1);
        show(to, a, -1);
        reassign();   // refresh feeder, waiting devices and player LEDs before the next sample
    }
    plat_mutex_unlock(&g.lock);
    return ok;
}

void npad_choose(int player, NpadChoice c, const char *id) {
    if (player < 1 || player > NPAD_CHOICE_PLAYERS) return;
    lock();
    g.choice[player - 1].kind = c;
    snprintf(g.choice[player - 1].id, sizeof g.choice[0].id, "%s", c == NPAD_CHOICE_DEVICE && id ? id : "");
    g.choice[player - 1].seen = 0;
    reassign();
    plat_mutex_unlock(&g.lock);
}

void npad_choices_settle(void) {
    lock();
    if (g.settled) {
        plat_mutex_unlock(&g.lock);
        return;
    }
    g.settled = 1;
    int fell = 0;
    for (int k = 0; k < NPAD_CHOICE_PLAYERS; k++)
        if (g.choice[k].kind == NPAD_CHOICE_DEVICE && !g.choice[k].seen) {
            rt_say("input: player %d's controller %s is not connected: player %d is automatic until it connects "
                   "(input.md#choosing-the-players)", k + 1, g.choice[k].id, k + 1);
            fell = 1;
        }
    if (fell)   // the automatic controllers seated while its npad was kept take the lowest free npads again
        for (int d = 0; d < MAX_DEVS; d++) {
            Dev *v = &g.devs[d];
            if (v->pad && v->how == NPAD_JOIN_OWN && v->want < 0 && v->half == HALF_BOTH && v->npad >= 0 &&
                g.np[v->npad].dev[0] == d && g.np[v->npad].dev[1] < 0)
                v->npad = -1;
        }
    reassign();
    plat_mutex_unlock(&g.lock);
}

// ---- sampling (g.lock held)
// A feeder's keys add to the npad's controller: buttons together; each stick from whichever is pushed further.
static void merge_into(PadState *to, const PadState *from) {
    to->buttons |= from->buttons;
    if ((int64_t)from->lx * from->lx + (int64_t)from->ly * from->ly > (int64_t)to->lx * to->lx + (int64_t)to->ly * to->ly)
        to->lx = from->lx, to->ly = from->ly;
    if ((int64_t)from->rx * from->rx + (int64_t)from->ry * from->ry > (int64_t)to->rx * to->rx + (int64_t)to->ry * to->ry)
        to->rx = from->rx, to->ry = from->ry;
}

// A stick is a circle on the console (nxnative: a calibrated stick stays inside the radius of AnalogStickMax): a
// device whose axes each reach full tilt is held inside it, keeping its direction.
static void stick_circle(int32_t *x, int32_t *y) {
    double r = sqrt((double)*x * *x + (double)*y * *y);
    if (r <= PAD_STICK_MAX) return;
    *x = (int32_t)(*x * PAD_STICK_MAX / r), *y = (int32_t)(*y * PAD_STICK_MAX / r);
}

// A gamepad's controls on the one Joy-Con it stands for: the stick is whichever of its two is tilted further, or the
// d-pad; the left side's buttons are their right side's twins.
static void onto_right(PadState *s) {
    static const uint64_t TWIN[][2] = {{PAD_L, PAD_R}, {PAD_ZL, PAD_ZR}, {PAD_MINUS, PAD_PLUS},
                                       {PAD_STICK_L, PAD_STICK_R}};
    for (size_t i = 0; i < sizeof TWIN / sizeof *TWIN; i++)
        if (s->buttons & TWIN[i][0]) s->buttons |= TWIN[i][1];
    PadState as = {.rx = s->lx, .ry = s->ly}, pad = {0};
    merge_into(s, &as);
    pad.rx = (s->buttons & PAD_RIGHT ? PAD_STICK_MAX : 0) - (s->buttons & PAD_LEFT ? PAD_STICK_MAX : 0);
    pad.ry = (s->buttons & PAD_UP ? PAD_STICK_MAX : 0) - (s->buttons & PAD_DOWN ? PAD_STICK_MAX : 0);
    stick_circle(&pad.rx, &pad.ry);
    merge_into(s, &pad);
}

// What one entry gives its npad: a whole controller and a pair all of the device's state; a Joy-Con only its own
// buttons and stick (a split pair's halves each take theirs from the one device).
static void entry_state(const Dev *v, PadState *s) {
    *s = v->last;
    if (!is_joy(v) || v->half == HALF_BOTH) return;
    if (v->stands_in) onto_right(s);
    if (v->half == HALF_LEFT) s->buttons &= PAD_LEFT_HALF, s->rx = s->ry = 0;
    else s->buttons &= PAD_RIGHT_HALF, s->lx = s->ly = 0;
}

// ---- a sample when the game reads. doc: docs/dev/reference/input.md#a-sample-when-the-game-reads
int npad_on_read;

// A round's buttons for the npad, with the presses no read has had yet and those being read. `withheld`: the menu or an
// applet has the controllers, what was pressed is not the game's.
static uint64_t presses_round(Presses *p, uint64_t buttons, uint64_t now, int withheld) {
    uint64_t pressed = buttons & ~p->held;
    p->held = buttons;
    if (now - p->read_ns > READ_GAP_NS) p->reading = 0;
    if (withheld || !p->reading) {
        p->kept = p->taken = 0;
        return buttons;
    }
    p->kept |= pressed;
    if (now - p->read_ns > READ_HOLD_NS) p->taken = 0;
    return buttons | p->kept | p->taken;
}

// A read begins: a new step lets go what the last one had. 1 when the newest sample still shows such a press.
static int presses_begin(Presses *p, uint64_t now) {
    int old = 0;
    if (!p->reading || now - p->step_ns > READ_STEP_NS) {
        old = (p->taken & ~p->held) != 0;
        p->taken = 0, p->step_ns = now;
    }
    p->reading = 1, p->read_ns = now;
    return old;
}

static void presses_taken(Presses *p) { p->taken |= p->kept, p->kept = 0; }

static uint64_t stick_bits(int32_t x, int32_t y, int shift) {
    uint64_t b = 0;
    if (x < -STICK_DIRECTION) b |= 1ull << (16 + shift);
    if (y > STICK_DIRECTION) b |= 1ull << (17 + shift);
    if (x > STICK_DIRECTION) b |= 1ull << (18 + shift);
    if (y < -STICK_DIRECTION) b |= 1ull << (19 + shift);
    return b;
}

// The six-axis lifos (hid_shmem_six_axis_lifo): the style each belongs to and the Joy-Con side it reads.
static const uint32_t LIFO_STYLE[6] = {STYLE_FULLKEY, STYLE_HANDHELD, STYLE_JOYDUAL, STYLE_JOYDUAL, STYLE_JOYLEFT,
                                       STYLE_JOYRIGHT};
static const int LIFO_SIDE[6] = {0, 0, 0, 1, 0, 1};

static void six_axis(int i, uint64_t now) {
    Npad *n = &g.np[i];
    for (int k = 0; k < 6; k++) {
        if (!n->six_on[k] || n->style != LIFO_STYLE[k]) continue;
        uint64_t dt = n->six_last_ns[k] && now > n->six_last_ns[k] ? now - n->six_last_ns[k] : SIX_AXIS_NS;
        if (dt > 50000000ull) dt = SIX_AXIS_NS;   // a gap (sensor stopped, host stalled): nothing turns across it
        n->six_last_ns[k] = now;
        SixAxisState s = {.delta_ns = (int64_t)dt, .sampling = (int64_t)++n->six_sampling[k]};
        int d = side_dev(n, LIFO_SIDE[k]);
        const Dev *v = d >= 0 ? &g.devs[d] : NULL;
        // a sensor with no reading this sample lies flat at rest (nxnative: acceleration 0, 0, -1 G)
        PadMotion pm = {{0, 0, -1}, {0, 0, 0}};
        int own = v && v->pad->sensors > 0, m = own ? side_motion(v, LIFO_SIDE[k]) : 0;
        if (own && v->last.motion_valid >> m & 1) pm = v->last.motion[m];
        if (own || (v && dsu_motion(i, &pm))) {
            MotionOut o;
            motion_step(&n->motion[k], &pm, (double)dt / 1e9, &o);
            memcpy(s.accel, o.accel, sizeof s.accel), memcpy(s.gyro, o.gyro, sizeof s.gyro);
            memcpy(s.angle, o.angle, sizeof s.angle), memcpy(s.direction, o.direction, sizeof s.direction);
            s.attributes = 1;   // IsConnected
        }
        // a controller without the sensor (or a JoyDual side with no Joy-Con): the samples keep coming, numbered, with
        // IsConnected clear and nothing measured (input.md#six-axis-sensors)
        hid_shmem_six_axis_sample(i, k, &s);
    }
}

// A controller in use: a button held or a stick tilted past a quarter of its range (a resting stick's drift stays well
// inside that). doc: docs/dev/reference/window.md#the-pointer
static int in_use(const PadState *s) {
    const int32_t q = PAD_STICK_MAX / 4;
    return s->connected && (s->buttons || s->lx > q || s->lx < -q || s->ly > q || s->ly < -q || s->rx > q ||
                            s->rx < -q || s->ry > q || s->ry < -q);
}

uint64_t npad_idle_ns(void) {
    lock();
    uint64_t idle = g.used ? g.round_ns - g.used_ns : UINT64_MAX;
    plat_mutex_unlock(&g.lock);
    return idle;
}

// Two threads make rounds and read their clock before the lock: time does not go back for the one that got it second.
static uint64_t later(uint64_t now) { return now > g.last_ns ? (g.last_ns = now) : g.last_ns; }

// One round, under the lock. six_axis_due 0: a round made for a read, which leaves the motion samples to the sampling
// thread's rounds, so their number and spacing do not depend on how often the game reads.
static void sample_round(uint64_t now, int six_axis_due) {
    int trace = FRAME_LINK_ON();
    int changed = 0;
    int on_read = __atomic_load_n(&npad_on_read, __ATOMIC_ACQUIRE);
    int withheld = __atomic_load_n(&g.applet_hold, __ATOMIC_RELAXED);
    if (on_read) {
        now = later(now);
        uint64_t session = plat_input_session();
        withheld |= session != g.session;         // the focus left (and perhaps returned) since the last round
        g.session = session;
    }
    for (int d = 0; d < MAX_DEVS; d++) {
        Dev *v = &g.devs[d];
        if (!v->pad) continue;
        PadState s;
        int e = 0;
        while (e < d && g.devs[e].pad != v->pad) e++;
        if (e < d) {   // a split pair's second entry: the device was sampled this round
            s = g.devs[e].last;
            if (trace) v->sample_ns = g.devs[e].sample_ns;
        } else {
            v->pad->sample(v->pad, now, &s);
            if (trace) v->sample_ns = plat_now_ns();
            stick_circle(&s.lx, &s.ly), stick_circle(&s.rx, &s.ry);
            s.buttons &= ~0xff0000ull;   // the stick directions are hid's
            int was = v->pressed;
            v->pressed = in_use(&s);
            if (v->pressed) g.used_ns = now, g.used = 1;
            if (v->pressed && !was) {   // a new press, so that two devices held at once do not trade places every round
                if (feeds_no1(d)) g.hand = d + 1;
                else if (g.np[0].dev[0] >= 0 && g.devs[g.np[0].dev[0]].pad == v->pad) g.hand = 0;
                look_update();
            }
            InputSample f = {v->pad->family, d, s.connected, s.buttons, s.lx, s.ly};
            if (g.filter && s.connected && g.filter(g.filter_ctx, &f)) {   // the menu holds it: nothing for the game
                s.buttons = 0, s.lx = s.ly = s.rx = s.ry = 0;
                g.withheld++, withheld = 1;
            }
            if (v->pad->own_layout) s.buttons = pad_layout_apply(pad_layout_now(), s.buttons);
        }
        if (!s.connected && !v->off) filter_disconnect(d);
        if ((!s.connected) != v->off) v->off = !s.connected, v->benched = 0, changed = 1;
        uint64_t mine = !v->stands_in && is_joy(v) && v->half != HALF_BOTH ? (v->half == HALF_LEFT ? PAD_LEFT_HALF : PAD_RIGHT_HALF) :
                                                            ~0ull;
        if (v->dropped && s.connected && (s.buttons & mine) && !(v->last.buttons & mine)) {   // a press turns it on
            v->dropped = 0, changed = 1;
            rt_log("hid: %s is back (a button was pressed)", v->pad->name);
        }
        v->last = s;
    }
    if (changed) reassign();
    int six = six_axis_due && now >= g.next_six_ns;
    if (six) g.next_six_ns = (g.next_six_ns ? g.next_six_ns : now) + SIX_AXIS_NS;
    if (six && g.next_six_ns <= now) g.next_six_ns = now + SIX_AXIS_NS;   // late: no burst of catch-up samples
    hid_shmem_batch(1);   // the round's samples are one run of writes into the game's read-only mapping
    for (int i = 0; i < HID_NPADS; i++) {
        Npad *n = &g.np[i];
        if (!n->touched) continue;
        PadState s = {0}, part;
        uint64_t sample_ns = 0;
        const PadState *ps = NULL;
        if (n->style) {
            entry_state(&g.devs[n->dev[0]], &s);
            if (trace) sample_ns = g.devs[n->dev[0]].sample_ns;
            if (n->dev[1] >= 0) {
                Dev *other = &g.devs[n->dev[1]];
                entry_state(other, &part), merge_into(&s, &part);
                if (trace && other->sample_ns > sample_ns) sample_ns = other->sample_ns;
            }
            for (int d = 0; d < MAX_DEVS; d++) {   // feeders of player 1, and left-out players when one is kept
                Dev *v = &g.devs[d];
                int feeds = v->pad && d != n->dev[0] && !v->off &&
                            ((v->how == NPAD_JOIN_PLAYER1 && v->npad == 0) || (v->benched && g.keep == 1));
                if (i == 0 && feeds) {
                    entry_state(v, &part), merge_into(&s, &part);
                    if (trace && v->sample_ns > sample_ns) sample_ns = v->sample_ns;
                }
            }
            if (__atomic_load_n(&g.applet_hold, __ATOMIC_RELAXED))   // a library applet in front: nothing for the game
                s.buttons = 0, s.lx = s.ly = s.rx = s.ry = 0;
            if (on_read) s.buttons = presses_round(&n->presses, s.buttons, now, withheld);
            s.buttons |= stick_bits(s.lx, s.ly, 0) | stick_bits(s.rx, s.ry, 4);
            ps = &s;
            write_identity(i);   // battery and charging follow the controller
        }
        if (trace) {
            // One sampler under the existing npad lock. Record transitions in the state actually offered to HID.
            typedef struct { uint64_t buttons; int32_t lx, ly, rx, ry; uint32_t style, attrs; } State;
            static State last[HID_NPADS];
            State state = {s.buttons, s.lx, s.ly, s.rx, s.ry, n->style, attributes(n)};
            if (!n->sampling || memcmp(&state, &last[i], sizeof state)) {
                frame_link_event((FrameLinkEvent){.event = "sample", .ns = sample_ns ? sample_ns : plat_now_ns(),
                    .pad = hid_npad_id(i),
                    .style = n->style, .sample = n->sampling, .buttons = s.buttons});
                last[i] = state;
            }
        }
        hid_shmem_npad_sample(i, n->style, n->sampling++, ps, attributes(n));
        if (six && ps) six_axis(i, now);
    }
    hid_shmem_batch(0);
    g.rounds++;
    g.round_ns = now;
}

void npad_tick(uint64_t now) {
    lock();
    sample_round(now, 1);
    hits_round();
    // player 1's look changed since the observers were last told: they are called after the lock is let go
    int tell = g.look.generation != g.told ? g.nobservers : 0;
    g.told = g.look.generation;
    void (*fn[NPAD_LOOK_OBSERVERS])(void *);
    void *ctx[NPAD_LOOK_OBSERVERS];
    for (int k = 0; k < tell; k++) fn[k] = g.observers[k].fn, ctx[k] = g.observers[k].ctx;
    plat_mutex_unlock(&g.lock);
    for (int k = 0; k < tell; k++) fn[k](ctx[k]);
}

int npad_read_at(uint64_t now, int i) {
    if (i < 0 || i >= HID_NPADS || __atomic_load_n(&g.applet_hold, __ATOMIC_RELAXED)) return 0;
    lock();
    now = later(now);
    Presses *p = &g.np[i].presses;
    int old = presses_begin(p, now), made = old || !g.reads || now - g.read_ns >= READ_SHARE_NS;
    if (made) sample_round(now, 0), g.read_ns = now, g.reads++;
    else g.shared++;
    presses_taken(p);   // every round shows the kept ones, so the newest sample has them
    plat_mutex_unlock(&g.lock);
    return made;
}

// On the game's thread, which keeps its core: the wait is the source's bound, and taking the core back could wait for
// another guest thread with no bound at all.
void npad_read(uint32_t id) {
    if (!__atomic_load_n(&npad_on_read, __ATOMIC_ACQUIRE) || !__atomic_load_n(&g.thread, __ATOMIC_ACQUIRE)) return;
    int i = hid_npad_index(id);
    if (i < 0) return;
    void (*ask)(void) = __atomic_load_n(&g.ask, __ATOMIC_ACQUIRE);
    if (ask) ask();
    npad_read_at(plat_now_ns() - g.start_ns, i);
}

void npad_read_source(void (*ask)(void)) { __atomic_store_n(&g.ask, ask, __ATOMIC_RELEASE); }

// Publish the function and its context together under the same lock that protects each call.
// doc: docs/dev/reference/input.md#the-menus-hold
void input_filter_set(InputFilter fn, void *ctx) {
    lock();
    g.filter = fn, g.filter_ctx = ctx;
    plat_mutex_unlock(&g.lock);
}

void npad_player1_look(NpadLook *out) {
    lock();
    *out = g.look;
    plat_mutex_unlock(&g.lock);
}

void npad_player_devices(const PadDevice *out[PLAYER_NPADS]) {
    lock();
    for (int i = 0; i < PLAYER_NPADS; i++) out[i] = g.np[i].style ? g.devs[g.np[i].dev[0]].pad : NULL;
    plat_mutex_unlock(&g.lock);
}

int npad_player_of(const PadDevice *d) {
    const PadDevice *on[PLAYER_NPADS];
    npad_player_devices(on);
    for (int i = 0; i < PLAYER_NPADS; i++)
        if (on[i] == d) return i;
    return -1;
}

uint32_t npad_player_changes(void) { return __atomic_load_n(&g.player_changes, __ATOMIC_ACQUIRE); }

int npad_look_observe(void (*fn)(void *ctx), void *ctx) {
    lock();
    int ok = g.nobservers < NPAD_LOOK_OBSERVERS;
    if (ok) g.observers[g.nobservers].fn = fn, g.observers[g.nobservers++].ctx = ctx;
    plat_mutex_unlock(&g.lock);
    return ok;
}

static void sampler(void *arg) {
    (void)arg;
    uint64_t next = plat_now_ns();
    while (!g.stop) {
        npad_tick(plat_now_ns() - g.start_ns);
        next += PERIOD_NS;
        uint64_t now = plat_now_ns();
        if (next > now) plat_sleep_ns(next - now);
        else next = now;   // late (a stalled host): no burst of catch-up samples
        static CaSite site;
        if (!site) site = ca_site("hid sampler: every 4 ms (a sample each time)");
        ca_wake(site, 1);
    }
}

void npad_start(void) {
    lock();
    if (!g.thread) {
        g.start_ns = plat_now_ns();
        PlatThread *t = plat_thread_start(sampler, NULL, 0, "hid sampler");
        __atomic_store_n(&g.thread, t, __ATOMIC_RELEASE);   // npad_read runs from now on
        if (!t) rt_fatal("hid: cannot start the sampling thread");
    }
    plat_mutex_unlock(&g.lock);
}

void hid_report(void) {
    g.stop = 1;
    lock();
    rt_log("hid: %llu sampling rounds, supported styles %#x, %d supported npad ids, %llu samples held by the menu",
           (unsigned long long)g.rounds, g.styles, g.nids, (unsigned long long)g.withheld);
    if (__atomic_load_n(&npad_on_read, __ATOMIC_ACQUIRE))
        rt_log("hid: input-on-read: %llu of the rounds were made for a read of the game, %llu reads shared one%s",
               (unsigned long long)g.reads, (unsigned long long)g.shared,
               g.reads ? "" : " (the generated GetNpadState does not call npad_read)");
    for (int i = 0; i < HID_NPADS; i++)
        if (g.np[i].touched)
            rt_log("hid: npad %s: %llu samples, %s", npad_name(i), (unsigned long long)g.np[i].sampling,
                   g.np[i].dev[0] >= 0 ? g.devs[g.np[i].dev[0]].pad->name : "no controller at exit");
    for (int d = 0; d < MAX_DEVS; d++)
        if (g.devs[d].pad)
            rt_log("hid: %s: %llu vibration values played", g.devs[d].pad->name,
                   (unsigned long long)g.devs[d].vibrations);
    vibration_note_report();
    rt_log("hid: %llu vibration values held back by the vibration setting",
           (unsigned long long)__atomic_load_n(&g_vib_off, __ATOMIC_RELAXED));
    hit_vibration_report();
    match_events_report();
    plat_mutex_unlock(&g.lock);
}

void npad_test_reset(void) {
    lock();
    hid_shmem_test_reset();
    for (int i = 0; i < HID_NPADS; i++) {
        KObject *ev = g.np[i].event;
        memset(&g.np[i], 0, sizeof g.np[i]);
        g.np[i].dev[0] = g.np[i].dev[1] = -1, g.np[i].event = ev;
    }
    memset(g.devs, 0, sizeof g.devs);
    g.hand = 0;
    g.styles = 0, g.nids = 0, g.ids_set = 0, g.active = 0, g.keep = 0, g.next_six_ns = 0;
    g.generation++;
    memset(g.choice, 0, sizeof g.choice);
    g.settled = 0;
    memset(&g.look, 0, sizeof g.look), g.told = 0, g.nobservers = 0;
    __atomic_add_fetch(&g.player_changes, 1, __ATOMIC_RELEASE);
    g.used = 0, g.used_ns = g.round_ns = 0, g.applet_hold = 0;
    g.read_ns = g.reads = g.shared = g.last_ns = 0, g.session = plat_input_session();
    memset(&g_hit, 0, sizeof g_hit), hit_vibration_test_reset();
    plat_mutex_unlock(&g.lock);
}

const char *npad_test_holder(int i) {
    if (i < 0 || i >= HID_NPADS) return NULL;
    lock();
    const char *name = g.np[i].dev[0] >= 0 ? g.devs[g.np[i].dev[0]].pad->name : NULL;
    plat_mutex_unlock(&g.lock);
    return name;
}
