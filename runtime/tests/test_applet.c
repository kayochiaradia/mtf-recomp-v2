// Self-tests of am's library applets and the controller applet, through domain messages as the SDK sends them
// (nn::applet and nn::la over ILibraryAppletCreator and ILibraryAppletAccessor), with controllers the test holds.
// doc: docs/dev/reference/services.md#the-controller-applet
#include <stdlib.h>
#include <string.h>

#include "base/result.h"
#include "input/hid_shmem.h"
#include "input/npad.h"
#include "input/pad.h"
#include "ipc/ipc.h"
#include "kernel/kernel.h"
#include "platform/platform.h"
#include "selftest.h"
#include "services/applet_controller.h"
#include "services/applet_library.h"
#include "services/services.h"

#define SFCI 0x49434653u
#define SFCO 0x4f434653u
#define MS 1000000ull
#define CREATOR 1u               // the creator is the domain's object 1
#define CONTROLLER_APPLET 0x0100000cu
#define NPAD(i) (0x9a00u + (uint32_t)(i) * 0x5000u)

// ---- controllers the test holds
typedef struct {
    PadState s;
} Pad;
static void pad_sample(PadDevice *d, uint64_t t, PadState *out) {
    (void)t;
    *out = ((Pad *)d->state)->s;
}
static PadDevice *pad_new(const char *name, Pad *p) {
    PadDevice *d = calloc(1, sizeof *d);
    *p = (Pad){.s = {.connected = 1, .battery = PAD_BATTERY_UNKNOWN}};
    *d = (PadDevice){.name = name, .kind = PAD_KIND_FULL, .sample = pad_sample, .state = p};
    return d;
}

static uint64_t g_now;   // npad's clock
// ms of npad's rounds, in real time too: the applet's thread looks at the controllers on its own clock
static void run_ms(int ms) {
    for (int k = 0; k < ms; k += 4) npad_tick(g_now += 4 * MS), plat_sleep_ns(4 * MS);
}

// The newest FullKey sample the game reads on npad i (its buttons); 0 when there is none.
static uint64_t game_buttons(int i) {
    uint64_t tail, count, b = 0;
    hid_shmem_read(NPAD(i) + 0x28 + 0x10, &tail, 8);
    hid_shmem_read(NPAD(i) + 0x28 + 0x18, &count, 8);
    if (count) hid_shmem_read(NPAD(i) + 0x28 + 0x20 + (uint32_t)tail * 0x30 + 8 + 8, &b, 8);
    return b;
}

// A fresh hid: the application's usual set-up (Pro Controller and the others, No1..No4 and Handheld) with n
// controllers connected, on No1..No<n>.
static void pads(Pad *p, PadDevice **d, int n) {
    static const uint32_t IDS[] = {0, 1, 2, 3, 0x20};
    static const char *const NAMES[] = {"pad 1", "pad 2", "pad 3"};
    npad_test_reset();
    for (int k = 0; k < n; k++) d[k] = pad_new(NAMES[k], &p[k]), npad_device_add(d[k], NPAD_JOIN_OWN);
    hid_npad_set_styles(0x1f);
    hid_npad_set_ids(IDS, 5);
    hid_npad_activate();
    run_ms(8);
}
static void pads_gone(PadDevice **d, int n) {
    for (int k = 0; k < n; k++) npad_device_remove(d[k]), free(d[k]);
    npad_test_reset();
}

// ---- domain messages, as the SDK's CMIF client lays them out
static uint32_t *msg(Cpu *c) {
    memset((void *)(uintptr_t)c->tpidrro, 0, 0x100);
    return (uint32_t *)(uintptr_t)c->tpidrro;
}

static uint32_t *raw_of(uint32_t *w) {
    unsigned i = 2;
    if (w[1] >> 31) {
        uint32_t s = w[2];
        i = 3 + (s & 1 ? 2 : 0) + ((s >> 1) & 15) + ((s >> 5) & 15);
    }
    i += 2 * ((w[0] >> 16) & 15) + 3 * (((w[0] >> 20) & 15) + ((w[0] >> 24) & 15) + ((w[0] >> 28) & 15));
    return (uint32_t *)(((uintptr_t)&w[i] + 15) & ~(uintptr_t)15);
}

typedef struct {
    uint64_t addr, size;
} Buf;

static void put_desc(uint32_t *d, Buf b) {   // an A or B buffer descriptor
    d[0] = (uint32_t)b.size;
    d[1] = (uint32_t)b.addr;
    d[2] = (uint32_t)((b.addr >> 36) & 7) << 2 | (uint32_t)((b.size >> 32) & 15) << 24 |
           (uint32_t)((b.addr >> 32) & 15) << 28;
}

// Command cmd of domain object obj on session h: n bytes of input, nobj objects sent, an A and a B buffer (size 0:
// none). Returns the reply's raw data: [0] the objects out, [4] SFCO, [6] the result, [8] the output, then the ids.
static uint32_t *dom(Cpu *c, uint32_t h, uint32_t obj, uint32_t cmd, const void *in, uint32_t n, const uint32_t *objs,
                     int nobj, Buf a, Buf b) {
    uint32_t *w = msg(c);
    uint32_t payload = 16 + ((n + 3) & ~3u);
    w[0] = 4 | (uint32_t)(a.size != 0) << 20 | (uint32_t)(b.size != 0) << 24;
    w[1] = 4 + 4 + payload / 4 + (uint32_t)nobj + 4;
    uint32_t *desc = &w[2];
    if (a.size) put_desc(desc, a), desc += 3;
    if (b.size) put_desc(desc, b);
    uint32_t *d = raw_of(w);
    d[0] = 1 | (uint32_t)nobj << 8 | payload << 16;
    d[1] = obj;
    d[4] = SFCI;
    d[6] = cmd;
    if (n) memcpy(&d[8], in, n);
    for (int k = 0; k < nobj; k++) d[4 + payload / 4 + (uint32_t)k] = objs[k];
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)h), 0);
    d = raw_of(w);
    CHECK_EQ(d[4], SFCO);
    return d;
}
static const Buf NOBUF = {0, 0};
#define CALL(c, h, obj, cmd) dom((c), (h), (obj), (cmd), NULL, 0, NULL, 0, NOBUF, NOBUF)

static void dom_close(Cpu *c, uint32_t h, uint32_t obj) {
    uint32_t *w = msg(c);
    w[0] = 4;
    w[1] = 16;
    uint32_t *d = raw_of(w);
    d[0] = 2;   // CloseVirtualHandle
    d[1] = obj;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)h), 0);
}

static uint64_t g_hbuf;   // WaitSynchronization's handle list
static int signalled(Cpu *c, uint32_t ev) {
    *(uint32_t *)(uintptr_t)g_hbuf = ev;
    return st_svc(c, 0x18, 4, (uint64_t)0, g_hbuf, (uint64_t)1, (uint64_t)0) == 0;
}

// A session on a new ILibraryAppletCreator, made a domain (its object 1), as GetLibraryAppletCreator's is.
static uint32_t creator_session(Cpu *c) {
    IpcObject *o = library_applet_creator_new();
    KObject *ks = ipc_session_new(o);
    ipc_object_unref(o);
    uint32_t h = 0;
    CHECK_EQ(kern_handle_add(ks, &h), 0);
    kern_obj_unref(ks);
    uint32_t *w = msg(c);
    w[0] = 5;   // control: ConvertCurrentObjectToDomain
    w[1] = 8;
    uint32_t *d = raw_of(w);
    d[0] = SFCI;
    CHECK_EQ(st_svc(c, 0x21, 1, (uint64_t)h), 0);
    CHECK_EQ(raw_of(w)[4], CREATOR);
    return h;
}

// CreateStorage, written through its accessor, which is then closed: the storage's id
static uint32_t storage(Cpu *c, uint32_t h, const void *data, uint64_t size) {
    int64_t n = (int64_t)size;
    uint32_t *d = dom(c, h, CREATOR, 10, &n, 8, NULL, 0, NOBUF, NOBUF);
    CHECK(d[6] == 0 && d[0] == 1);
    uint32_t sid = d[8];
    d = CALL(c, h, sid, 0);   // Open
    uint32_t aid = d[8];
    uint64_t buf = st_alloc(size);
    memcpy((void *)(uintptr_t)buf, data, size);
    int64_t off = 0;
    d = dom(c, h, aid, 10, &off, 8, NULL, 0, (Buf){buf, size}, NOBUF);   // Write
    CHECK_EQ(d[6], 0);
    dom_close(c, h, aid);
    return sid;
}

// PushInData of a storage holding data, which the application then lets go (as nn::la does)
static void push(Cpu *c, uint32_t h, uint32_t acc, const void *data, uint64_t size) {
    uint32_t sid = storage(c, h, data, size);
    CHECK_EQ(dom(c, h, acc, 100, NULL, 0, &sid, 1, NOBUF, NOBUF)[6], 0);
    dom_close(c, h, sid);
}

// ShowControllerSupportCore's request up to Start: the accessor's id; its state-changed event into *ev.
static uint32_t start(Cpu *c, uint32_t h, int mode, const uint8_t *arg, uint32_t *ev) {
    struct {
        uint32_t id, mode;
        uint64_t thread;
    } create = {CONTROLLER_APPLET, 0, 1};
    uint32_t *d = dom(c, h, CREATOR, 3, &create, sizeof create, NULL, 0, NOBUF, NOBUF);
    CHECK(d[6] == 0 && d[0] == 1);
    uint32_t acc = d[8];
    CALL(c, h, acc, 0);   // GetAppletStateChangedEvent: a copy handle
    uint32_t *w = (uint32_t *)(uintptr_t)c->tpidrro;
    CHECK(w[1] >> 31 && ((w[2] >> 1) & 15) == 1);
    *ev = w[3];
    uint8_t common[0x20] = {1, 0, 0, 0, 0x20, 0, 0, 0, 9};   // CommonArguments: version 1, size, library version 9
    uint8_t priv[0x14] = {0x14, 0, 0, 0, 0x30, 0x04, 0, 0, 0, 0, (uint8_t)mode, 0, 0x1f, 0, 0, 0, 1, 0, 0, 0};
    push(c, h, acc, common, sizeof common);
    push(c, h, acc, priv, sizeof priv);
    push(c, h, acc, arg, 0x430);
    uint8_t params[0x20] = {0};
    CHECK_EQ(dom(c, h, acc, 90, params, sizeof params, NULL, 0, NOBUF, NOBUF)[6], 0);
    CHECK_EQ(CALL(c, h, acc, 10)[6], 0);   // Start
    return acc;
}

// ControllerSupportArg: min, max, take over, single mode; colours and texts for player 1 and 2
static void arg_of(uint8_t *arg, int min, int max, int take_over, int single) {
    memset(arg, 0, 0x430);
    arg[0] = (uint8_t)min, arg[1] = (uint8_t)max, arg[2] = (uint8_t)take_over, arg[3] = 1, arg[4] = 1;
    arg[5] = (uint8_t)single;
    arg[6] = 1;
    uint32_t red = 0xff3c3ce6u, blue = 0xffe66e28u;
    memcpy(arg + 7, &red, 4), memcpy(arg + 11, &blue, 4);
    arg[0x27] = 1;
    strcpy((char *)arg + 0x28, "Serves first");
}

// Buttons b down on p for a few of the applet's looks, then let go (it waits for A and B to be released before it
// ends, as the press that closed it is not the game's).
static void press(Pad *p, uint64_t b) {
    p->s.buttons = b;
    run_ms(64);
    p->s.buttons = 0;
}

static void notice_seen(void *ctx) { (void)ctx; }

static int wait_active(void) {
    for (int k = 0; k < 250 && !applet_controller_active(); k++) run_ms(4);
    return applet_controller_active();
}

static int wait_end(Cpu *c, uint32_t ev) {
    for (int k = 0; k < 500; k++) {
        if (signalled(c, ev)) return 1;
        run_ms(4);
    }
    return 0;
}

// What the applet answered: GetResult, then the one storage popped (0xc bytes), then none.
static void answer(Cpu *c, uint32_t h, uint32_t acc, int *count, uint32_t *selected, uint32_t *result) {
    CHECK_EQ(CALL(c, h, acc, 30)[6], 0);   // GetResult: a normal end, whatever the player chose
    uint32_t *d = CALL(c, h, acc, 101);    // PopOutData
    CHECK(d[6] == 0 && d[0] == 1);
    uint32_t sid = d[8];
    d = CALL(c, h, sid, 0);
    uint32_t aid = d[8];
    d = CALL(c, h, aid, 0);   // GetSize
    CHECK_EQ(d[8], 0xc);
    uint64_t buf = st_alloc(0x10);
    int64_t off = 0;
    CHECK_EQ(dom(c, h, aid, 11, &off, 8, NULL, 0, NOBUF, (Buf){buf, 0xc})[6], 0);   // Read
    const uint8_t *r = (const uint8_t *)(uintptr_t)buf;
    *count = (int8_t)r[0];
    memcpy(selected, r + 4, 4), memcpy(result, r + 8, 4);
    dom_close(c, h, aid), dom_close(c, h, sid);
    CHECK_EQ(CALL(c, h, acc, 101)[6], R_AM(2));   // no more storages
}

// ---- the controller applet: confirm, the hold on the game, the focus, cancel, take over off, single mode, the strap
// guide
static void t_controller(Cpu *c) {
    g_hbuf = st_alloc(0x1000);
    uint32_t h = creator_session(c);
    Pad p[3];
    PadDevice *d[3];
    uint8_t arg[0x430];
    uint32_t ev, sel, res;
    int count;

    // 2 to 4 players with two in, A held when it opens: no answer until A goes down again; the game reads nothing
    pads(p, d, 2);
    p[0].s.buttons = PAD_A;
    run_ms(8);
    arg_of(arg, 2, 4, 1, 0);
    uint32_t acc = start(c, h, 0, arg, &ev);
    CHECK(wait_active());
    CHECK_EQ(applet_focus(), 2);   // out of focus: a library applet is in front
    applet_focus_menu(1);
    CHECK_EQ(applet_focus(), 3);   // HOME before the applet
    applet_focus_menu(0);
    CHECK_EQ(applet_focus(), 2);
    run_ms(80);
    CHECK(applet_controller_active());   // the press it opened with does not count
    CHECK_EQ(game_buttons(0), 0);        // held from the game
    ControllerAppletView v;
    applet_controller_view(&v);
    CHECK(v.screen == CONTROLLER_APPLET_SUPPORT && v.min == 2 && v.max == 4 && v.count == 2 && v.can_confirm);
    CHECK(v.present == 3 && v.has_colors && v.colors[0] == 0xff3c3ce6u && v.has_explain);
    CHECK(!strcmp(v.explain[0], "Serves first") && v.explain[1][0] == 0);
    p[0].s.buttons = 0;
    run_ms(60);
    press(&p[0], PAD_A);   // A down: confirmed
    CHECK(wait_end(c, ev));
    CHECK(!applet_controller_active());
    CHECK_EQ(applet_focus(), 1);
    answer(c, h, acc, &count, &sel, &res);
    CHECK(count == 2 && sel == 0 && res == 0);
    uint32_t ids[8];
    CHECK_EQ(hid_npad_players(ids, 8), 2);
    p[1].s.buttons = PAD_X;
    run_ms(8);
    CHECK_EQ(game_buttons(1), PAD_X);   // the game reads its controllers again
    dom_close(c, h, acc), st_svc(c, 0x16, 1, (uint64_t)ev);
    pads_gone(d, 2);

    // 3 players asked, 2 in: A cannot confirm; B cancels (result 2: 2202-3102 for the SDK)
    pads(p, d, 2);
    arg_of(arg, 3, 4, 1, 0);
    acc = start(c, h, 0, arg, &ev);
    CHECK(wait_active());
    run_ms(40);
    applet_controller_view(&v);
    CHECK(v.count == 2 && !v.can_confirm);
    p[1].s.buttons = PAD_A;
    run_ms(80);
    CHECK(applet_controller_active());
    press(&p[1], PAD_A | PAD_B);   // B goes down, A still held
    CHECK(wait_end(c, ev));
    answer(c, h, acc, &count, &sel, &res);
    CHECK(count == 2 && sel == 0 && res == 2);
    dom_close(c, h, acc), st_svc(c, 0x16, 1, (uint64_t)ev);
    pads_gone(d, 2);

    // take over off: every controller is disconnected; a press joins (and is not also the answer); then A confirms
    pads(p, d, 2);
    arg_of(arg, 1, 2, 0, 0);
    acc = start(c, h, 0, arg, &ev);
    CHECK(wait_active());
    run_ms(40);
    applet_controller_view(&v);
    CHECK(v.count == 0 && !v.can_confirm && !v.take_over);
    p[1].s.buttons = PAD_A;   // pad 2 joins: No1
    run_ms(80);
    CHECK(applet_controller_active());
    applet_controller_view(&v);
    CHECK(v.count == 1 && v.present == 1);
    p[1].s.buttons = 0;
    run_ms(60);
    press(&p[1], PAD_A);
    CHECK(wait_end(c, ev));
    answer(c, h, acc, &count, &sel, &res);
    CHECK(count == 1 && sel == 0 && res == 0);
    CHECK_EQ(hid_npad_players(ids, 8), 1);   // pad 1 stays off until its own press
    dom_close(c, h, acc), st_svc(c, 0x16, 1, (uint64_t)ev);
    pads_gone(d, 2);

    // single mode: one player, the others left out
    pads(p, d, 2);
    arg_of(arg, 0, 4, 1, 1);
    acc = start(c, h, 0, arg, &ev);
    CHECK(wait_active());
    run_ms(40);
    applet_controller_view(&v);
    CHECK(v.single && v.max == 1 && v.count == 1);
    press(&p[0], PAD_A);
    CHECK(wait_end(c, ev));
    answer(c, h, acc, &count, &sel, &res);
    CHECK(count == 1 && res == 0);
    CHECK_EQ(hid_npad_players(ids, 8), 1);   // the other controller is left out (its buttons feed player 1)
    dom_close(c, h, acc), st_svc(c, 0x16, 1, (uint64_t)ev);
    pads_gone(d, 2);

    // the strap guide (mode 1, the SDK's default argument): B closes it, result 0
    pads(p, d, 1);
    arg_of(arg, 0, 4, 1, 0);
    acc = start(c, h, 1, arg, &ev);
    CHECK(wait_active());
    run_ms(40);
    applet_controller_view(&v);
    CHECK(v.screen == CONTROLLER_APPLET_STRAP_GUIDE);
    press(&p[0], PAD_B);
    CHECK(wait_end(c, ev));
    answer(c, h, acc, &count, &sel, &res);
    CHECK_EQ(res, 0);
    dom_close(c, h, acc), st_svc(c, 0x16, 1, (uint64_t)ev);
    // The system and application error viewers share the same foreground and dismissal behavior. What this program does
    // not have is said in words, any other result by its code.
    static const struct { uint32_t result; const char *title; } SHOWN[] = {
        {R_MODULE(110, 300), "ui.online.unavailable.title"}, {R_MODULE(203, 66), NULL},
        {STREAMPLAY_UNAVAILABLE, "ui.gameshare.unavailable.title"}};
    for (int i = 0; i < 3; i++) {
        uint32_t create[] = {i ? 0x0100000e : 0xe, 0, 1, 0};
        acc = dom(c, h, CREATOR, 3, create, sizeof create, NULL, 0, NOBUF, NOBUF)[8];
        CALL(c, h, acc, 0);
        ev = ((uint32_t *)(uintptr_t)c->tpidrro)[3];
        uint32_t common[8] = {1, 32}, error[5] = {0, 0, 0, 0, SHOWN[i].result};
        push(c, h, acc, (uint8_t *)common, sizeof common);
        push(c, h, acc, (uint8_t *)error, sizeof error);
        CHECK_EQ(CALL(c, h, acc, 10)[6], 0);
        CHECK(wait_active());
        run_ms(60);
        applet_controller_view(&v);
        CHECK(v.screen == (SHOWN[i].title ? APPLET_NOTICE_VIEW : APPLET_ERROR_VIEW) && v.error_code == error[4]);
        CHECK(!SHOWN[i].title || (!strcmp(v.title_key, SHOWN[i].title) && v.body_key));
        press(&p[0], PAD_A);
        CHECK(wait_end(c, ev));
        dom_close(c, h, acc);
        st_svc(c, 0x16, 1, (uint64_t)ev);
    }
    // a notice of ours: only with a screen to draw it, and it closes as the others do
    CHECK(applet_controller_observe(notice_seen, NULL));
    CHECK(applet_show_notice("ui.save.refused.title", "ui.save.refused.body", "C:/saves/x"));
    CHECK(wait_active());
    run_ms(60);
    applet_controller_view(&v);
    CHECK(v.screen == APPLET_NOTICE_VIEW && !strcmp(v.path, "C:/saves/x") && !strcmp(v.title_key, "ui.save.refused.title"));
    CHECK(!applet_show_notice("ui.save.refused.title", "ui.save.refused.body", ""));   // one at a time
    press(&p[0], PAD_A);
    for (int i = 0; i < 200 && applet_controller_active(); i++) run_ms(10);
    CHECK(!applet_controller_active());
    pads_gone(d, 1);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)h), 0);
}

// ---- the library applet objects: what an application may get wrong, answered as am does
static void t_library(Cpu *c) {
    g_hbuf = st_alloc(0x1000);
    uint32_t h = creator_session(c);
    int64_t n = -1;
    CHECK_EQ(dom(c, h, CREATOR, 10, &n, 8, NULL, 0, NOBUF, NOBUF)[6], R_INVALID_SIZE);   // CreateStorage(-1)
    struct {
        uint32_t id, mode;
        uint64_t thread;
    } create = {CONTROLLER_APPLET, 0, 1};
    uint32_t *d = dom(c, h, CREATOR, 3, &create, sizeof create, NULL, 0, NOBUF, NOBUF);
    uint32_t acc = d[8];
    CHECK_EQ(CALL(c, h, acc, 101)[6], R_AM(2));   // PopOutData before anything: none
    uint32_t creator = CREATOR;                     // PushInData of something that is not a storage
    CHECK_EQ(dom(c, h, acc, 100, NULL, 0, &creator, 1, NOBUF, NOBUF)[6], R_INVALID_HANDLE);
    CHECK_EQ(dom(c, h, acc, 90, NULL, 0, NULL, 0, NOBUF, NOBUF)[6], R_INVALID_SIZE);   // 90 wants its 0x20 bytes
    uint8_t x[4] = {1, 2, 3, 4};
    uint32_t sid = storage(c, h, x, sizeof x);
    CHECK_EQ(dom(c, h, acc, 100, NULL, 0, &sid, 1, NOBUF, NOBUF)[6], 0);
    dom_close(c, h, acc);   // never started: closed with its storage
    dom_close(c, h, sid);
    CHECK_EQ(st_svc(c, 0x16, 1, (uint64_t)h), 0);
}

const SelfTest st_applet[] = {
    {"applet-library", NULL, t_library},
    {"applet-controller", NULL, t_controller},
    {NULL, NULL, NULL},
};
