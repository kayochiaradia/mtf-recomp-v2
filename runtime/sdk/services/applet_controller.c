// The controller applet: hid's library applet behind nn::hid::ShowControllerSupport and ShowControllerStrapGuide,
// run as am runs it (applet_library.c) with the players read from hid's npads. doc:
// docs/dev/reference/services.md#the-controller-applet
//
// What the application sends and reads, from this SDK's own code (nn::hid::ShowControllerSupport sdk+0x6805b0,
// ShowControllerStrapGuide sdk+0x6806d0 and nn::hid::detail::ShowControllerSupportCore sdk+0x6801d0, read instruction
// by instruction; docs/research/controls-plano-14.md#the-controller-applet): CreateLibraryApplet(AppletId 0x0100000c,
// mode 0 all foreground); three storages pushed in: nn::la's common arguments (library applet version 9),
// ControllerSupportArgPrivate (0x14 bytes: its size, the argument's size 0x430, two flags, the mode, the caller, the
// supported style set, the Joy-Con hold type), then ControllerSupportArg (0x430 bytes, the layout of version 7 and
// later: 8 players); then Start and the wait; then one storage popped, 0xc bytes: {s8 player count, 3 bytes, u32
// selected npad id, u32 result}, whose result 0 is success, 2 is 2202-3102 and anything else 2202-3101. The strap
// guide is the same request in mode 1 with the SDK's default argument. switchbrew's "Controller Applet" page gives the
// same layouts; the canceled value 2 is also the one emulators of the yuzu line answer (ControllerSupportResult
// Cancel = 2: a value read, no code taken).
//
// Its screen is ours (runtime/ui, ui_applet.c): the players 1 to max with the controller on each, or the strap guide.
// This file decides from the controllers themselves (npad_players_now): A confirms once at least the minimum of
// players is there, B cancels; the strap guide closes on either. The game's own controller reads are held while it
// is in front (npad_applet_hold), as the console gives the controllers to the applet.
#include "applet_controller.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "applet_library.h"
#include "base/log.h"
#include "input/npad.h"
#include "kernel/kernel.h"
#include "platform/platform.h"

#define COMMON_SIZE 0x20            // nn::la's CommonArguments
#define PRIV_SIZE 0x14
#define ARG_SIZE 0x430              // ControllerSupportArg since library applet version 7 (8 players)
#define RESULT_SIZE 0xc
#define POLL_NS 16000000ull         // the applet looks at the controllers about 60 times a second
#define RELEASE_WAIT_NS 2000000000ull
enum { RESULT_OK = 0, RESULT_CANCELED = 2 };

static struct {
    PlatMutex lock;                 // view, observers
    ControllerAppletView view;
    struct {
        void (*fn)(void *ctx);
        void *ctx;
    } obs[4];
    int nobs;
} g;

void applet_controller_view(ControllerAppletView *out) {
    plat_mutex_lock(&g.lock);
    *out = g.view;
    plat_mutex_unlock(&g.lock);
}

int applet_controller_active(void) {
    plat_mutex_lock(&g.lock);
    int a = g.view.active;
    plat_mutex_unlock(&g.lock);
    return a;
}

int applet_controller_observe(void (*fn)(void *ctx), void *ctx) {
    plat_mutex_lock(&g.lock);
    int ok = g.nobs < (int)(sizeof g.obs / sizeof *g.obs);
    if (ok) g.obs[g.nobs].fn = fn, g.obs[g.nobs++].ctx = ctx;
    plat_mutex_unlock(&g.lock);
    return ok;
}

// The view changed: its generation moves and the observers (the menu's thread) are told, outside the lock.
static void publish(const ControllerAppletView *v) {
    plat_mutex_lock(&g.lock);
    uint32_t gen = g.view.generation + 1;
    g.view = *v, g.view.generation = gen;
    int n = g.nobs;
    void (*fn[4])(void *);
    void *ctx[4];
    for (int k = 0; k < n; k++) fn[k] = g.obs[k].fn, ctx[k] = g.obs[k].ctx;
    plat_mutex_unlock(&g.lock);
    for (int k = 0; k < n; k++) fn[k](ctx[k]);
}

// The request, as ControllerSupportArg lays it (switchbrew: min @0, max @1, take over @2, left justify @3, permit
// dual @4, single mode @5, colours on @6 and 8 u32 @7, explain text on @0x27 and 8 x 0x81 bytes @0x28): the player
// counts clamped to 1..8 and 0..max (an assumption: what the console does with counts out of range was not read),
// one player in single mode. Left justify and permit dual are not read: they change how the console's applet lays the
// players out and whether two Joy-Cons may be one player, which this host's screen and hid do not distinguish
// (services.md#the-controller-applet, assumptions).
static void read_arg(const uint8_t *arg, ControllerAppletView *v) {
    int min = (int8_t)arg[0], max = (int8_t)arg[1];
    v->max = max < 1 ? 1 : max > CONTROLLER_APPLET_PLAYERS ? CONTROLLER_APPLET_PLAYERS : max;
    v->min = min < 0 ? 0 : min > v->max ? v->max : min;
    v->take_over = arg[2] != 0, v->single = arg[5] != 0;
    if (v->single) v->min = v->max = 1;
    v->has_colors = arg[6] != 0;
    memcpy(v->colors, arg + 7, sizeof v->colors);
    v->has_explain = arg[0x27] != 0;
    for (int k = 0; k < CONTROLLER_APPLET_PLAYERS; k++) {
        memcpy(v->explain[k], arg + 0x28 + k * CONTROLLER_APPLET_EXPLAIN, CONTROLLER_APPLET_EXPLAIN);
        v->explain[k][CONTROLLER_APPLET_EXPLAIN - 1] = 0;
    }
}

// The players now, into the view.
static void look(ControllerAppletView *v, NpadPlayersNow *now) {
    npad_players_now(v->max, now);
    v->count = now->count, v->present = now->present;
    memcpy(v->family, now->family, sizeof v->family);
    v->can_confirm = v->screen == CONTROLLER_APPLET_STRAP_GUIDE || v->count >= (v->min > 0 ? v->min : 1);
}

// The player's answer: 1 confirmed, 0 canceled (B; or the application closed the applet, which the SDK never does).
// A press counts as it goes down, and only in a look where the players (or their controllers) did not change: a
// controller's first press, which joins it (input.md#players), is not also the confirmation. A or B already held when
// it opened counts once let go and pressed again. On the strap guide either one closes it.
static int answer(LibApplet *a, ControllerAppletView *v) {
    uint64_t prev = ~0ull;
    uint32_t last = ~0u;
    for (;;) {
        if (a && lib_applet_exit_requested(a)) return 0;   // a: NULL for a notice of ours
        NpadPlayersNow now;
        const char *before[CONTROLLER_APPLET_PLAYERS];
        memcpy(before, v->family, sizeof before);
        look(v, &now);
        int changed = now.present != last || memcmp(before, v->family, sizeof before);
        if (changed || !v->active) v->active = 1, publish(v);
        uint64_t down = now.buttons & ~prev;
        prev = now.buttons, last = now.present;
        if (!changed && v->screen == CONTROLLER_APPLET_STRAP_GUIDE && (down & (PAD_A | PAD_B))) return 1;
        if (!changed && (down & PAD_B)) return 0;
        if (!changed && (down & PAD_A) && v->can_confirm) return 1;
        plat_sleep_ns(POLL_NS);
    }
}

static void push_result(LibApplet *a, int count, uint32_t selected, uint32_t result) {
    uint8_t out[RESULT_SIZE] = {0};
    out[0] = (uint8_t)(int8_t)count;
    memcpy(out + 4, &selected, 4), memcpy(out + 8, &result, 4);
    lib_applet_push_out(a, out, sizeof out);
}

static uint32_t run(LibApplet *a) {
    uint8_t common[COMMON_SIZE], priv[PRIV_SIZE] = {0}, arg[ARG_SIZE] = {0};
    uint64_t ncommon = 0, npriv = 0, narg = 0;
    int ok = lib_applet_pop_in(a, common, sizeof common, &ncommon) && lib_applet_pop_in(a, priv, sizeof priv, &npriv) &&
             lib_applet_pop_in(a, arg, sizeof arg, &narg);
    uint32_t arg_size;
    memcpy(&arg_size, priv + 4, 4);
    int mode = priv[0xa];
    if (!ok || npriv != PRIV_SIZE || arg_size != ARG_SIZE || narg != ARG_SIZE ||
        (mode != CONTROLLER_APPLET_SUPPORT && mode != CONTROLLER_APPLET_STRAP_GUIDE)) {
        // ShowControllerSupportCore sends nothing else (it aborts on mode 2 itself); the console's answer to anything
        // else is not known: the run ends naming it, as an IPC command this host does not answer does
        rt_say("applet: controller applet: storages of %llu, %llu and %llu bytes, mode %d, argument size %#x: not a "
               "request this SDK sends, and this host does not answer it: the run ends here "
               "(docs/dev/reference/services.md#the-controller-applet)", (unsigned long long)ncommon,
               (unsigned long long)npriv, (unsigned long long)narg, mode, arg_size);
        kern_exit_process(79, "a controller applet request this host does not answer");
    }
    ControllerAppletView v = {0};
    v.screen = (ControllerAppletScreen)mode;
    read_arg(arg, &v);
    uint32_t styles;
    memcpy(&styles, priv + 0xc, 4);
    if (mode == CONTROLLER_APPLET_STRAP_GUIDE) rt_log("applet: controller applet: the strap guide");
    else
        rt_log("applet: controller applet: %d to %d players%s, take over %d, styles %#x, explain text %s", v.min, v.max,
               v.single ? " (single mode)" : "", v.take_over, styles, v.has_explain ? "yes" : "no");
    // "disconnects the controllers when not enabled" (switchbrew): each comes back at a button press, in order
    NpadPlayersNow now;
    if (mode == CONTROLLER_APPLET_SUPPORT && !v.take_over) {
        npad_players_now(CONTROLLER_APPLET_PLAYERS, &now);
        for (int i = 0; i < CONTROLLER_APPLET_PLAYERS; i++)
            if (now.present >> i & 1) hid_npad_disconnect(hid_npad_id(i));
    }
    npad_applet_hold(1);
    int confirmed = answer(a, &v);
    for (uint64_t t0 = plat_now_ns(); plat_now_ns() - t0 < RELEASE_WAIT_NS; plat_sleep_ns(POLL_NS)) {
        npad_players_now(CONTROLLER_APPLET_PLAYERS, &now);   // the press that closed it is not the game's
        if (!(now.buttons & (PAD_A | PAD_B))) break;
    }
    if (mode == CONTROLLER_APPLET_SUPPORT && confirmed) hid_npad_keep_players(v.max);
    npad_players_now(CONTROLLER_APPLET_PLAYERS, &now);
    int count = v.single ? 1 : now.count;   // single mode answers one player, as the console's does
    uint32_t result = mode == CONTROLLER_APPLET_STRAP_GUIDE || confirmed ? RESULT_OK : RESULT_CANCELED;
    push_result(a, count, now.first, result);
    v.active = 0, v.count = now.count, v.present = now.present;
    publish(&v);
    npad_applet_hold(0);
    rt_log("applet: controller applet %s: %d player%s, the first on npad %#x",
           mode == CONTROLLER_APPLET_STRAP_GUIDE ? "closed" : confirmed ? "confirmed" : "canceled", count,
           count == 1 ? "" : "s", now.first);
    return 0;
}

// The error viewer shares the controller overlay, input and watchdog suspension.
void applet_show_error(LibApplet *a, uint32_t result, const char *title_key, const char *body_key) {
    ControllerAppletView v = {.screen = title_key ? APPLET_NOTICE_VIEW : APPLET_ERROR_VIEW, .error_code = result,
                              .max = CONTROLLER_APPLET_PLAYERS, .title_key = title_key, .body_key = body_key};
    npad_applet_hold(1);
    answer(a, &v);
    v.active = 0;
    publish(&v);
    npad_applet_hold(0);
}

static void notice_main(void *arg) {
    ControllerAppletView *v = arg;
    npad_applet_hold(1);
    answer(NULL, v);
    v->active = 0;
    publish(v);
    npad_applet_hold(0);
    rt_log("applet: the notice %s was read", v->title_key);
    free(v);
}

int applet_show_notice(const char *title_key, const char *body_key, const char *path) {
    plat_mutex_lock(&g.lock);
    int can = g.nobs > 0 && !g.view.active;
    plat_mutex_unlock(&g.lock);
    ControllerAppletView *v = can ? calloc(1, sizeof *v) : NULL;
    if (!v) return 0;
    v->screen = APPLET_NOTICE_VIEW, v->max = CONTROLLER_APPLET_PLAYERS;
    v->title_key = title_key, v->body_key = body_key;
    snprintf(v->path, sizeof v->path, "%s", path);
    PlatThread *t = plat_thread_start(notice_main, v, 0, "notice");
    if (!t) free(v);
    else plat_thread_detach(t);
    return t != NULL;
}

const LibAppletKind APPLET_CONTROLLER = {0x0100000cu, "controller applet", run};
