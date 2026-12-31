// Self-tests of the controllers: the pad script, the keyboard and gamepad maps, hid's shared memory as the SDK reads
// it, the players on the npads (connecting, leaving, DisconnectNpad, swapping, the controller applet's limit, 4
// players), the six-axis sensors, vibration, the hid service's commands, and friend:u.
// doc: docs/dev/reference/input.md#how-to-test-it
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/result.h"
#include "input/hid_shmem.h"
#include "input/input.h"
#include "input/npad.h"
#include "input/pad_gamepad.h"
#include "input/pad_hd.h"
#include "input/pad_buttons.h"
#include "input/pad_hd_page.h"
#include "input/pad_hd_volume.h"
#include "input/pad_map.h"
#include "input/rumble.h"
#include "kernel/kernel.h"
#include "memory/mem.h"
#include "platform/platform.h"
#include "selftest.h"
#include "services/services.h"

#define NPAD(i) (0x9a00u + (uint32_t)(i) * 0x5000u)
#define MS 1000000ull

// ---- a controller the tests hold: its state is what they set, its vibration what it was sent, its player number
// what npad.c lit
typedef struct { PadState s; PadVibration v[2]; int vibrations, player; } TestPad;
static void tp_sample(PadDevice *d, uint64_t t, PadState *out) {
    (void)t;
    *out = ((TestPad *)d->state)->s;
}
static void tp_vibrate(PadDevice *d, int side, const PadVibration *v) {
    TestPad *p = d->state;
    p->v[side] = *v;
    p->vibrations++;
}
static void tp_player(PadDevice *d, int player) { ((TestPad *)d->state)->player = player; }
// A controller of `kind` with motion sensors (a pair: one in each Joy-Con), rumble and player lights.
static PadDevice *kind_pad(const char *name, TestPad *tp, PadKind kind) {
    PadDevice *d = calloc(1, sizeof *d);
    *tp = (TestPad){.s = {.connected = 1, .battery = PAD_BATTERY_UNKNOWN}};
    *d = (PadDevice){.name = name, .kind = kind, .sensors = kind == PAD_KIND_JOY_PAIR ? 2 : 1,
                     .vibration = PAD_VIB_RUMBLE, .colors = {0xFF112233u, 0xFF445566u, 0xFF778899u, 0xFFAABBCCu},
                     .sample = tp_sample, .vibrate = tp_vibrate, .set_player = tp_player, .state = tp};
    return d;
}
static PadDevice *test_pad(const char *name, TestPad *tp) { return kind_pad(name, tp, PAD_KIND_FULL); }

static uint32_t sh32(uint32_t off) {
    uint32_t v;
    hid_shmem_read(off, &v, 4);
    return v;
}
static uint64_t sh64(uint32_t off) {
    uint64_t v;
    hid_shmem_read(off, &v, 8);
    return v;
}
typedef struct { uint64_t sampling, buttons; int32_t lx, ly, rx, ry; uint32_t attr, pad; } Common;
// The newest entry of npad i's style lifo at `lifo` (0x28 FullKey, 0x378 Handheld...); 0 when it has none.
static int newest(int i, uint32_t lifo, Common *e) {
    uint32_t at = NPAD(i) + lifo;
    if (!sh64(at + 0x18)) return 0;
    hid_shmem_read(at + 0x20 + (uint32_t)sh64(at + 0x10) * 0x30 + 8, e, sizeof *e);
    return 1;
}
static int newest_six(int i, uint32_t lifo, SixAxisState *s) {
    uint32_t at = NPAD(i) + lifo;
    if (!sh64(at + 0x18)) return 0;
    hid_shmem_read(at + 0x20 + (uint32_t)sh64(at + 0x10) * 0x68 + 8, s, sizeof *s);
    return 1;
}

static uint64_t g_hbuf;   // guest memory for WaitSynchronization's handle list
static uint32_t style_event(uint32_t id) {
    KObject *ev = hid_npad_style_event(id);
    uint32_t h = 0;
    if (ev) kern_handle_add(ev, &h), kern_obj_unref(ev);
    return h;
}
// 1 when the event is signalled (and clears it)
static int signalled(Cpu *c, uint32_t h) {
    if (!g_hbuf) g_hbuf = st_alloc(0x1000);
    *(uint32_t *)(uintptr_t)g_hbuf = h;
    int on = st_svc(c, 0x18, 4, (uint64_t)0, g_hbuf, (uint64_t)1, (uint64_t)0) == 0;
    st_svc(c, 0x17, 1, (uint64_t)h);   // ResetSignal
    return on;
}

// The application's usual set-up: Pro Controller, Handheld, Joy-Cons; No1..No4 and Handheld; activated.
static const PadDevice *player1(void) {
    const PadDevice *on[PLAYER_NPADS];
    npad_player_devices(on);
    return on[0];
}

static void app_setup(void) {
    static const uint32_t IDS[] = {0, 1, 2, 3, 0x20};
    hid_npad_set_styles(0x1f);
    hid_npad_set_ids(IDS, 5);
    hid_npad_activate();
}

// A mode for one Joy-Con only (Modo realista sets the styles to JoyLeft and JoyRight): a gamepad with a motion sensor
// stands in for a right Joy-Con, either stick and the d-pad on its stick; one without a sensor stays out, as on the
// console; back in the other modes it is the whole controller again.
static void t_stand_in(Cpu *c) {
    (void)c;
    npad_test_reset();
    TestPad tp, tx;
    PadDevice *xbox = test_pad("no sensor", &tx), *pad = test_pad("gamepad", &tp);
    xbox->sensors = 0;
    npad_device_add(xbox, NPAD_JOIN_OWN), npad_device_add(pad, NPAD_JOIN_OWN);
    app_setup();
    CHECK(hid_npad_style(0) == 1 && hid_npad_style(1) == 1);   // both FullKey
    hid_npad_set_styles(0x18);
    uint32_t to;
    hid_npad_joy_single(0, 0, &to), hid_npad_joy_single(1, 0, &to);
    int i = hid_npad_style(0) ? 0 : 1;
    CHECK_EQ(hid_npad_style((uint32_t)i), 16);          // JoyRight
    CHECK_EQ(hid_npad_style((uint32_t)!i), 0);
    CHECK_EQ(sh32(NPAD(i) + 0x4188), 0x20);             // the device type
    tp.s.buttons = PAD_A | PAD_L | PAD_MINUS, tp.s.lx = PAD_STICK_MAX;
    tp.s.motion_valid = 1, tp.s.motion[0] = (PadMotion){{0, 0, -1}, {0, 0, 0.5f}};
    hid_npad_six_axis(0x00010007u | (uint32_t)i << 8, 1);   // the handle the game starts for a right Joy-Con
    npad_tick(0);
    Common e;
    CHECK(newest(i, 0xd68, &e));
    CHECK_EQ(e.buttons, PAD_A | PAD_R | PAD_PLUS | 1ull << 22);   // the stick right
    CHECK(e.rx == PAD_STICK_MAX && e.lx == 0);
    SixAxisState six;
    CHECK(newest_six(i, 0x3a80, &six) && six.gyro[2] == 0.5f && six.attributes == 1);
    tp.s.buttons = PAD_UP, tp.s.lx = 0;
    npad_tick(4 * MS);
    CHECK(newest(i, 0xd68, &e) && e.ry == PAD_STICK_MAX && e.buttons == 1ull << 21);
    hid_npad_set_styles(0x1f);
    CHECK(hid_npad_style(0) == 1 && hid_npad_style(1) == 1);
    npad_tick(8 * MS);
    CHECK(newest(i, 0x28, &e) && e.buttons == PAD_UP);
    npad_device_remove(pad), npad_device_remove(xbox);
    free(pad), free(xbox);
}

// ---- the pad script
static void t_pad_script(Cpu *c) {
    (void)c;
    char dir[1000], path[1100];
    CHECK(st_folder("input", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    snprintf(path, sizeof path, "%s/pad.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f) return;
    fputs("# a tap of A, then up with the left stick half up\n1.0 A\n1.5 -\n2 UP+LY=0.5\n"
          "3 GZ=0.25+AX=0.5   # turning about z, tilted\n4 OFF\n5 B\n", f);
    fclose(f);
    PadDevice *d = pad_script_new(path);
    PadState s;
    d->sample(d, 0, &s);
    CHECK_EQ(s.buttons, 0);
    CHECK_EQ(s.connected, 1);
    CHECK_EQ(s.motion_valid, 0);   // no motion item: at rest (npad.c reads it flat)
    CHECK_EQ(s.battery, PAD_BATTERY_UNKNOWN);
    d->sample(d, 1000 * MS, &s);
    CHECK_EQ(s.buttons, PAD_A);
    d->sample(d, 1499999999ull, &s);
    CHECK_EQ(s.buttons, PAD_A);
    d->sample(d, 1500 * MS, &s);
    CHECK_EQ(s.buttons, 0);
    d->sample(d, 2500 * MS, &s);
    CHECK_EQ(s.buttons, PAD_UP);
    CHECK_EQ(s.ly, PAD_STICK_MAX / 2);
    d->sample(d, 3500 * MS, &s);
    CHECK_EQ(s.motion_valid, 1);
    CHECK(s.motion[0].gyro[2] == 0.25f && s.motion[0].accel[0] == 0.5f && s.motion[0].accel[2] == -1.0f);
    d->sample(d, 4500 * MS, &s);
    CHECK_EQ(s.connected, 0);    // OFF
    d->sample(d, 5500 * MS, &s);
    CHECK_EQ(s.connected, 1);
    CHECK_EQ(s.buttons, PAD_B);
    CHECK_EQ(d->kind, PAD_KIND_FULL);   // a Pro Controller
    CHECK_EQ(d->sensors, 1);
    CHECK(d->vibrate == NULL);   // no actuator
}

// ---- the keyboard and gamepad maps
static uint8_t g_keys[PLAT_KEY_COUNT];

static void t_maps(Cpu *c) {
    (void)c;
    KeyMap m;
    char why[300];
    PadState s;
    CHECK(pad_map_keyboard("default", &m, why, sizeof why));
    memset(g_keys, 0, sizeof g_keys);
    g_keys[PLAT_KEY_W] = g_keys[PLAT_KEY_D] = g_keys[PLAT_KEY_L] = g_keys[PLAT_KEY_UP] = 1;
    pad_map_keys_sample(&m, g_keys, &s);
    CHECK_EQ(s.buttons, PAD_A | PAD_UP);
    CHECK_EQ(s.lx, PAD_STICK_MAX);
    CHECK_EQ(s.ly, PAD_STICK_MAX);   // npad.c holds the diagonal inside the stick's circle
    g_keys[PLAT_KEY_S] = 1;          // up and down together cancel
    pad_map_keys_sample(&m, g_keys, &s);
    CHECK_EQ(s.ly, 0);
    memset(g_keys, 0, sizeof g_keys);
    g_keys[PLAT_KEY_ENTER] = g_keys[PLAT_KEY_ESCAPE] = g_keys[PLAT_KEY_K] = 1;
    pad_map_keys_sample(&m, g_keys, &s);
    CHECK_EQ(s.buttons, PAD_A | PAD_PLUS | PAD_B);
    // the option's changes: A on SPACE only, B on no key
    CHECK(pad_map_keyboard("A=SPACE,B=none", &m, why, sizeof why));
    pad_map_keys_sample(&m, g_keys, &s);
    CHECK_EQ(s.buttons, PAD_PLUS);
    g_keys[PLAT_KEY_SPACE] = 1;
    pad_map_keys_sample(&m, g_keys, &s);
    CHECK_EQ(s.buttons, PAD_PLUS | PAD_A);
    CHECK(!pad_map_keyboard("A=NOKEY", &m, why, sizeof why));
    CHECK(!pad_map_keyboard("JUMP=SPACE", &m, why, sizeof why));
    CHECK(!pad_map_keyboard("A=Q/W/E/R", &m, why, sizeof why));   // three keys at most
    CHECK(strstr(why, "A=Q/W/E/R") != NULL);
    memset(g_keys, 0, sizeof g_keys);
    // the platform's key state: what the window reports, all let go when it loses the focus
    plat_key_set(PLAT_KEY_Q, 1);
    CHECK_EQ(plat_key_down(PLAT_KEY_Q), 1);
    plat_keys_release();
    CHECK_EQ(plat_key_down(PLAT_KEY_Q), 0);

    // gamepads: by position, an Xbox pad's A (south) is the Switch's B; by label it is A; a Nintendo pad is the same
    // both ways; a PlayStation pad (shapes, no letters) goes by position
    GpDesc xbox = {.name = "x", .vendor = 0x045e, .product = 0x0b12, .type = GP_TYPE_XBOXONE, .labels = {'A', 'B', 'X', 'Y'}};
    GpDesc pro = {.name = "p", .vendor = 0x057e, .product = 0x2009, .type = GP_TYPE_SWITCH_PRO, .labels = {'B', 'A', 'Y', 'X'}};
    GpDesc ps = {.name = "d", .vendor = 0x054c, .product = 0x0ce6, .type = GP_TYPE_PS5};
    GpRaw raw = {.buttons = 1u << GP_SOUTH | 1u << GP_START | 1u << GP_GUIDE | 1u << GP_LEFT_PADDLE1, .lt = 30000,
                 .rt = 10000};
    pad_map_gamepad(&xbox, PAD_KIND_FULL, GP_FACE_POSITION, &raw, &s);
    CHECK_EQ(s.buttons, PAD_B | PAD_PLUS | PAD_ZL);   // HOME is the system's; ZR not past half travel; a paddle is none
    CHECK_EQ(s.battery, PAD_BATTERY_UNKNOWN);
    pad_map_gamepad(&xbox, PAD_KIND_FULL, GP_FACE_LABEL, &raw, &s);
    CHECK_EQ(s.buttons, PAD_A | PAD_PLUS | PAD_ZL);
    pad_map_gamepad(&pro, PAD_KIND_FULL, GP_FACE_LABEL, &raw, &s);
    CHECK_EQ(s.buttons, PAD_B | PAD_PLUS | PAD_ZL);
    pad_map_gamepad(&ps, PAD_KIND_FULL, GP_FACE_LABEL, &raw, &s);
    CHECK_EQ(s.buttons, PAD_B | PAD_PLUS | PAD_ZL);
    // a Joy-Con's rail buttons: the left one's SL and SR, the right one's SR and SL (SDL's paddle order)
    raw = (GpRaw){.buttons = 1u << GP_LEFT_PADDLE1 | 1u << GP_LEFT_PADDLE2 | 1u << GP_RIGHT_PADDLE1 | 1u << GP_RIGHT_PADDLE2};
    pad_map_gamepad(&pro, PAD_KIND_JOY_PAIR, GP_FACE_LABEL, &raw, &s);
    CHECK_EQ(s.buttons, PAD_LEFT_SL | PAD_LEFT_SR | PAD_RIGHT_SL | PAD_RIGHT_SR);
    raw = (GpRaw){.buttons = 1u << GP_RIGHT_PADDLE1};
    pad_map_gamepad(&pro, PAD_KIND_JOY_RIGHT, GP_FACE_LABEL, &raw, &s);
    CHECK_EQ(s.buttons, PAD_RIGHT_SR);
    raw = (GpRaw){.lx = 7000, .rx = 8600};   // an Xbox stick resting off centre: inside Microsoft's dead zones
    pad_map_gamepad(&xbox, PAD_KIND_FULL, GP_FACE_LABEL, &raw, &s);
    CHECK(s.lx == 0 && s.rx == 0);
    pad_map_gamepad(&ps, PAD_KIND_FULL, GP_FACE_LABEL, &raw, &s);
    CHECK(s.lx > 3000 && s.rx > 5000);
    GpDesc steam = xbox;
    steam.stand_in = 1;                      // Steam already applied its own
    pad_map_gamepad(&steam, PAD_KIND_FULL, GP_FACE_LABEL, &raw, &s);
    CHECK(s.lx > 3000);
    pad_map_set_dead_zone(30);               // the player's value, for every gamepad
    pad_map_gamepad(&ps, PAD_KIND_FULL, GP_FACE_LABEL, &raw, &s);
    CHECK(s.lx == 0 && s.rx == 0);
    pad_map_set_dead_zone(0);
    pad_map_gamepad(&xbox, PAD_KIND_FULL, GP_FACE_LABEL, &raw, &s);
    CHECK(s.lx > 6900 && s.lx < 7100);
    pad_map_set_dead_zone(-1);
    raw = (GpRaw){.lx = 2000, .ly = -2000, .rx = 32767, .ry = 0};   // inside the dead zone (8.6 %); full right
    pad_map_gamepad(&ps, PAD_KIND_FULL, GP_FACE_POSITION, &raw, &s);
    CHECK_EQ(s.lx, 0);
    CHECK_EQ(s.ly, 0);
    CHECK_EQ(s.rx, PAD_STICK_MAX);
    CHECK_EQ(s.ry, 0);
    GpFace face;
    CHECK(pad_map_face("label", &face) && face == GP_FACE_LABEL);
    CHECK(pad_map_face("position", &face) && face == GP_FACE_POSITION);
    CHECK(!pad_map_face("xbox", &face));
    // batteries: SDL's percent as nn::hid's levels (plain rumble's motors: input-rumble)
    CHECK_EQ(pad_map_battery(-1), PAD_BATTERY_UNKNOWN);
    CHECK_EQ(pad_map_battery(0), 0);
    CHECK_EQ(pad_map_battery(50), 2);
    CHECK_EQ(pad_map_battery(100), 4);
    // the fallback mapping of a joystick SDL does not know: only what it has, commas out of the name
    char fb[512];
    CHECK(pad_map_fallback("03000000790000000600000000000000", "Pad, generic", 10, 4, 1, fb, sizeof fb));
    CHECK(!strcmp(fb, "03000000790000000600000000000000,Pad  generic,y:b0,b:b1,a:b2,x:b3,leftshoulder:b4,"
                      "rightshoulder:b5,lefttrigger:b6,righttrigger:b7,back:b8,start:b9,leftx:a0,lefty:a1,rightx:a2,"
                      "righty:a3,dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8"));
    CHECK(!pad_map_fallback("0300", "wheel", 3, 2, 0, fb, sizeof fb));   // three buttons: not a gamepad
    // motion: a gamepad lying flat, face up, turning left (counterclockwise seen from above) at 1 rad/s, in SDL's
    // terms, reads in the console's as gravity down the z axis and a positive turn about z
    float a[3] = {0, 9.80665f, 0}, g[3] = {0, 1, 0};
    PadMotion pm;
    pad_map_motion(a, g, &pm);
    CHECK(fabsf(pm.accel[0]) < 1e-6f && fabsf(pm.accel[1]) < 1e-6f && fabsf(pm.accel[2] + 1) < 1e-6f);
    CHECK(fabsf(pm.gyro[2] - 1 / (2 * (float)M_PI)) < 1e-6f && fabsf(pm.gyro[0]) < 1e-6f);
    // tilted toward the player (the top edge up): SDL's z (toward the player) reads the reaction, the console's y
    // (away) the gravity: both say the far edge is up
    float a2[3] = {0, 0, 9.80665f};
    pad_map_motion(a2, g, &pm);
    CHECK(fabsf(pm.accel[1] - 1) < 1e-6f);
}

// ---- the shared memory, mapped as the SDK maps it
static void t_hid_shmem(Cpu *c) {
    npad_test_reset();
    uint32_t h;
    CHECK_EQ(kern_handle_add(hid_shmem(), &h), 0);
    uint64_t a = mem_region("stack").base + 0x800000;
    CHECK_EQ(st_svc(c, 0x13, 4, (uint64_t)h, a, (uint64_t)HID_SHMEM_SIZE, (uint64_t)MEM_PERM_R), 0);
    volatile uint64_t *q = (volatile uint64_t *)(uintptr_t)a;
    // the format: every lifo holds 17 entries, the input detector's 2
    CHECK_EQ(q[0x8 / 8], 17);                         // the first device lifo
    CHECK_EQ(q[0x3ba08 / 8], 17);                     // the last
    CHECK_EQ(q[(0x9a00 + 0x30) / 8], 17);             // npad 0, full key
    CHECK_EQ(q[(0x9a00 + 0x1758 + 8) / 8], 17);       // npad 0, full key six-axis
    CHECK_EQ(q[(0x9a00 + 9 * 0x5000 + 0x4230) / 8], 17);
    CHECK_EQ(q[0x5208 / 8], 2);
    TestPad tp;
    PadDevice *d = test_pad("pad 1", &tp);
    uint32_t eh = style_event(0);
    npad_device_add(d, NPAD_JOIN_OWN);
    CHECK_EQ(hid_npad_style(0), 0);                  // not before the application set the npads up
    hid_npad_set_styles(0x1f);
    uint32_t ids[] = {0, 1, 0x20};
    hid_npad_set_ids(ids, 3);
    CHECK_EQ(hid_npad_style(0), 0);                  // nor before ActivateNpad
    hid_npad_activate();
    CHECK_EQ(hid_npad_style(0), 1);
    CHECK(signalled(c, eh));                         // the style event
    volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)a;
    CHECK_EQ(w[0x9a00 / 4], 1);                      // FullKey, read through the guest's mapping
    CHECK_EQ(w[(0x9a00 + 0x8) / 4], 0);              // its colour: Ok
    CHECK_EQ(w[(0x9a00 + 0xc) / 4], 0xFF112233u);
    CHECK_EQ(w[(0x9a00 + 0x14) / 4], 2);             // Joy-Con colour: no controller
    CHECK_EQ(w[(0x9a00 + 0x4188) / 4], 1);           // device type FullKey
    CHECK_EQ(sh32(NPAD(0) + 0x419c), 4);             // battery full
    CHECK_EQ(sh32(NPAD(0) + 0x4190), 0xe800);        // system properties: ABXY, +/-, d-pad
    CHECK_EQ(hid_npad_style(1), 0);
    tp.s.buttons = PAD_A | PAD_ZR, tp.s.lx = -PAD_STICK_MAX;
    for (uint64_t t = 0; t < 5; t++) npad_tick(t * 4 * MS);
    Common e, h2;
    CHECK(newest(0, 0x28, &e));
    CHECK_EQ(e.attr, 1);                             // connected
    CHECK_EQ(e.buttons, PAD_A | PAD_ZR | 1ull << 16);   // + the left stick's "left" (hid's, past half travel)
    CHECK_EQ((uint32_t)e.lx, (uint32_t)-PAD_STICK_MAX);
    CHECK_EQ(e.sampling, 4);
    CHECK_EQ(sh64(NPAD(0) + 0x28 + 0x18), 5);        // five entries
    CHECK(newest(0, 0x378, &h2));                    // handheld: sampled, not connected
    CHECK_EQ(h2.attr, 0);
    CHECK_EQ(h2.sampling, 4);
    CHECK(!newest(1, 0x28, &e));                     // No2 never had a controller: nothing written
    for (uint64_t t = 5; t < 40; t++) npad_tick(t * 4 * MS);
    CHECK_EQ(sh64(NPAD(0) + 0x28 + 0x18), 17);       // full
    uint64_t tail = sh64(NPAD(0) + 0x28 + 0x10), prev = (tail + 16) % 17;
    CHECK_EQ(sh64(NPAD(0) + 0x28 + 0x20 + (uint32_t)tail * 0x30 + 8),
             sh64(NPAD(0) + 0x28 + 0x20 + (uint32_t)prev * 0x30 + 8) + 1);   // consecutive sampling numbers
    CHECK_EQ(sh64(NPAD(0) + 0x28 + 0x20 + (uint32_t)tail * 0x30) & 1, 0);     // an even sequence: written whole
    CHECK_EQ(st_svc(c, 0x14, 3, (uint64_t)h, a, (uint64_t)HID_SHMEM_SIZE), 0);
    st_svc(c, 0x16, 1, (uint64_t)h), st_svc(c, 0x16, 1, (uint64_t)eh);
    npad_test_reset();
}

// ---- players: up to 4 controllers assigned as a console does; leaving, coming back, DisconnectNpad, swap, the
// controller applet's limit, the keyboard feeding player 1
static void t_players(Cpu *c) {
    npad_test_reset();
    TestPad tp[5];
    PadDevice *d[5];
    char names[5][16];
    for (int k = 0; k < 5; k++) snprintf(names[k], sizeof names[k], "pad %d", k + 1), d[k] = test_pad(names[k], &tp[k]);
    uint32_t ev[4];
    for (int k = 0; k < 4; k++) ev[k] = style_event((uint32_t)k);
    for (int k = 0; k < 4; k++) npad_device_add(d[k], NPAD_JOIN_OWN);
    app_setup();
    for (int k = 0; k < 4; k++) CHECK_EQ(hid_npad_style((uint32_t)k), 1);   // 4 players on No1..No4, in order
    for (int k = 0; k < 4; k++) CHECK(signalled(c, ev[k]));
    uint32_t ids[8];
    CHECK_EQ(hid_npad_players(ids, 8), 4);
    CHECK_EQ(ids[3], 3);
    npad_device_add(d[4], NPAD_JOIN_OWN);            // a fifth: No5 is not supported, it waits
    CHECK_EQ(hid_npad_waiting(), 1);
    CHECK_EQ(hid_npad_style(4), 0);
    // each player's buttons on its own npad
    for (int k = 0; k < 4; k++) tp[k].s.buttons = 1ull << k;
    npad_tick(0);
    Common e;
    for (int k = 0; k < 4; k++) CHECK(newest(k, 0x28, &e) && e.buttons == 1ull << k && e.attr == 1);
    // player 2 goes away: No2 empties (its event), the fifth controller takes it (the lowest free npad)
    tp[1].s.connected = 0;
    npad_tick(4 * MS);
    CHECK(signalled(c, ev[1]));
    CHECK_EQ(hid_npad_style(1), 1);                  // pad 5 now
    CHECK_EQ(hid_npad_waiting(), 0);
    tp[4].s.buttons = PAD_X;
    npad_tick(8 * MS);
    CHECK(newest(1, 0x28, &e) && e.buttons == PAD_X);
    tp[1].s.connected = 1;                           // pad 2 comes back: every supported npad is taken
    npad_tick(12 * MS);
    CHECK_EQ(hid_npad_waiting(), 1);
    // DisconnectNpad(No3): off until a button is pressed; pad 2, waiting, takes No3 meanwhile
    CHECK_EQ(hid_npad_disconnect(2), 1);
    CHECK(signalled(c, ev[2]));
    CHECK_EQ(hid_npad_style(2), 1);
    npad_tick(16 * MS);
    CHECK_EQ(hid_npad_disconnect(2), 1);             // and off goes pad 2 too
    CHECK_EQ(hid_npad_style(2), 0);
    CHECK_EQ(hid_npad_disconnect(5), 0);             // No6: nothing on it
    tp[2].s.buttons = 0;
    npad_tick(20 * MS);
    CHECK(newest(2, 0x28, &e) && e.attr == 0);       // its lifo reads not connected
    CHECK_EQ(hid_npad_style(2), 0);                  // held buttons do not count; a new press does
    tp[2].s.buttons = PAD_A;
    npad_tick(24 * MS);
    CHECK_EQ(hid_npad_style(2), 1);
    // SwapNpadAssignment(No1, No2): pad 1's buttons on No2 and pad 5's on No1, both events signalled
    signalled(c, ev[0]), signalled(c, ev[1]);
    CHECK_EQ(hid_npad_swap(0, 1), 0);
    tp[0].s.buttons = PAD_L, tp[4].s.buttons = PAD_R;
    npad_tick(28 * MS);
    CHECK(newest(0, 0x28, &e) && e.buttons == PAD_R);
    CHECK(newest(1, 0x28, &e) && e.buttons == PAD_L);
    CHECK(signalled(c, ev[0]) && signalled(c, ev[1]));
    CHECK_EQ(hid_npad_merge(0, 1), R_HID(601));      // not single Joy-Cons
    CHECK_EQ(hid_npad_merge(5, 6), 0);               // two empty npads
    // the controller applet keeps one player: the others' npads empty and their buttons feed player 1
    hid_npad_keep_players(1);
    CHECK_EQ(hid_npad_players(ids, 8), 1);
    for (int k = 1; k < 4; k++) CHECK_EQ(hid_npad_style((uint32_t)k), 0);
    tp[3].s.buttons = PAD_PLUS;
    npad_tick(32 * MS);
    CHECK(newest(0, 0x28, &e) && e.buttons == (PAD_R | PAD_PLUS | PAD_L | PAD_A));
    NpadPlayersNow now;                              // what the applet reads: one player, everyone's buttons
    npad_players_now(4, &now);
    CHECK_EQ(now.count, 1);
    CHECK_EQ(now.first, 0);
    CHECK_EQ(now.present, 1);                        // No1 only
    CHECK_EQ(now.buttons & PAD_PLUS, PAD_PLUS);
    hid_npad_keep_players(0);                        // lifted: everyone is back, lowest npads first
    npad_players_now(2, &now);
    CHECK_EQ(now.count, 2);                          // counted among No1..No<max> only
    CHECK_EQ(now.present, 0xf);
    CHECK_EQ(hid_npad_players(ids, 8), 4);
    // the application supports No1 and No2 only: players 3 and 4 leave their npads and wait
    static const uint32_t TWO[] = {0, 1};
    hid_npad_set_ids(TWO, 2);
    CHECK_EQ(hid_npad_players(ids, 8), 2);
    CHECK_EQ(hid_npad_waiting(), 2);                 // pads 3 and 4 (pad 2 is still off)
    for (int k = 0; k < 5; k++) npad_device_remove(d[k]);
    CHECK_EQ(hid_npad_players(ids, 8), 0);
    // the keyboard alone is player 1; a gamepad that connects takes No1 and the keys add to it
    app_setup();
    TestPad kb, gp;
    PadDevice *dk = test_pad("keyboard", &kb), *dg = test_pad("gamepad", &gp);
    npad_device_add(dk, NPAD_JOIN_PLAYER1);
    CHECK_EQ(hid_npad_style(0), 1);
    kb.s.buttons = PAD_A, kb.s.lx = PAD_STICK_MAX;
    npad_tick(36 * MS);
    CHECK(newest(0, 0x28, &e) && e.buttons == (PAD_A | 1ull << 18) && e.lx == PAD_STICK_MAX);   // + stick right
    npad_device_add(dg, NPAD_JOIN_OWN);
    CHECK_EQ(hid_npad_players(ids, 8), 1);           // the keyboard is no second player
    gp.s.buttons = PAD_B, gp.s.lx = PAD_STICK_MAX / 2;
    npad_tick(40 * MS);
    CHECK(newest(0, 0x28, &e) && e.buttons == (PAD_A | PAD_B | 1ull << 18) && e.lx == PAD_STICK_MAX);   // the stick pushed further
    gp.s.lx = PAD_STICK_MAX, gp.s.ly = PAD_STICK_MAX;  // a square corner: held on the stick's circle
    kb.s.lx = 0;
    npad_tick(44 * MS);
    CHECK(newest(0, 0x28, &e) && e.lx == e.ly && e.lx > PAD_STICK_MAX * 7 / 10 && e.lx < PAD_STICK_MAX * 71 / 100);
    npad_device_remove(dg);
    CHECK_EQ(hid_npad_style(0), 0);                  // No1 has no controller: the game asks for one (the applet)
    npad_tick(48 * MS);
    CHECK_EQ(hid_npad_style(0), 0);                  // a key held since before does not bring it back
    kb.s.buttons = 0;
    npad_tick(50 * MS);
    kb.s.buttons = PAD_A;
    npad_tick(52 * MS);
    CHECK_EQ(hid_npad_style(0), 1);                  // a key: the keyboard is player 1 again
    CHECK(newest(0, 0x28, &e) && e.buttons == PAD_A);   // and that key reaches the game
    for (int k = 0; k < 4; k++) st_svc(c, 0x16, 1, (uint64_t)ev[k]);
    npad_test_reset();
}

// ---- the six-axis sensor: units, axes, sampling, a turn integrated into the angle and the direction
static void t_six_axis(Cpu *c) {
    (void)c;
    npad_test_reset();
    TestPad tp;
    PadDevice *d = test_pad("pad 1", &tp);
    npad_device_add(d, NPAD_JOIN_OWN);
    app_setup();
    tp.s.motion_valid = 1, tp.s.motion[0] = (PadMotion){{0, 0, -1}, {0, 0, 0.25f}};   // flat, turning left
    npad_tick(0);
    SixAxisState s;
    CHECK(!newest_six(0, 0x1758, &s));               // not started: nothing written
    hid_npad_six_axis(0x00000003u, 1);               // FullKey, No1, device 0
    hid_npad_six_axis(0x00000004u, 1);               // Handheld style on No1: started, but No1 shows FullKey
    for (uint64_t k = 1; k <= 201; k++) npad_tick(k * 5 * MS);
    CHECK(newest_six(0, 0x1758, &s));
    CHECK_EQ(s.sampling, 201);
    CHECK_EQ(s.delta_ns, 5 * MS);
    CHECK_EQ(s.attributes, 1);                       // connected
    CHECK(s.accel[2] == -1.0f && s.gyro[2] == 0.25f);
    CHECK(fabsf(s.angle[2] - 0.25f) < 1e-3f);        // a quarter turn in a second
    CHECK(fabsf(s.direction[0]) < 0.01f && fabsf(s.direction[1] - 1) < 0.01f);   // x now points where y did
    CHECK(fabsf(s.direction[8] - 1) < 0.01f);        // z still up
    CHECK(!newest_six(0, 0x1e60, &s));               // the Handheld sensor: no Handheld controller, no samples
    // a sensor with no reading this sample reads flat and still
    tp.s.motion_valid = 0;
    npad_tick(202 * 5 * MS);
    CHECK(newest_six(0, 0x1758, &s) && s.accel[2] == -1.0f && s.gyro[2] == 0.0f && s.attributes == 1);
    hid_npad_six_axis(0x00000003u, 0);               // stopped: no more samples
    npad_tick(203 * 5 * MS);
    CHECK(newest_six(0, 0x1758, &s) && s.sampling == 202);
    CHECK_EQ(hid_shmem_six_axis_lifo(5, 1), 3);      // JoyDual right
    // the game's own handles: 0x00020003, 0x00022004, 0x00000006, 0x00010007 (input.md#six-axis-sensors)
    CHECK_EQ(hid_shmem_six_axis_lifo(3, 2), 0);
    CHECK_EQ(hid_shmem_six_axis_lifo(4, 2), 1);
    CHECK_EQ(hid_shmem_six_axis_lifo(6, 0), 4);
    CHECK_EQ(hid_shmem_six_axis_lifo(7, 1), 5);
    CHECK_EQ(hid_shmem_six_axis_lifo(3, 3), -1);
    npad_device_remove(d);
    // a controller without the sensor (an Xbox pad, the keyboard): the samples keep coming, numbered, IsConnected
    // clear and nothing measured
    npad_test_reset();
    d = test_pad("no sensor", &tp);
    d->sensors = 0;
    tp.s.motion_valid = 1, tp.s.motion[0] = (PadMotion){{0, 0, -1}, {0, 0, 0.25f}};   // ignored: no sensor
    npad_device_add(d, NPAD_JOIN_OWN);
    app_setup();
    hid_npad_six_axis(0x00000003u, 1);
    for (uint64_t k = 1; k <= 3; k++) npad_tick(k * 5 * MS);
    CHECK(newest_six(0, 0x1758, &s));
    CHECK_EQ(s.sampling, 3);
    CHECK_EQ(s.attributes, 0);
    CHECK(s.accel[2] == 0.0f && s.gyro[2] == 0.0f && s.direction[0] == 0.0f);
    npad_device_remove(d);
    npad_test_reset();
}

// ---- Joy-Cons as the console assigns them (input.md#joy-cons): a pair is one JoyDual player; single assignment
// splits it (left stays, right to the lowest free npad, both held sideways); merging joins them again; a lone Joy-Con
// is half a JoyDual in the Dual mode and JoyLeft / JoyRight in the Single one
static void t_joycons(Cpu *c) {
    (void)c;
    npad_test_reset();
    TestPad tp, tl, tr;
    PadDevice *pair = kind_pad("pair", &tp, PAD_KIND_JOY_PAIR);
    npad_device_add(pair, NPAD_JOIN_OWN);
    app_setup();
    CHECK_EQ(hid_npad_style(0), 4);                  // JoyDual
    CHECK_EQ(sh32(NPAD(0) + 0x4188), 0x30);          // device type: JoyLeft | JoyRight
    CHECK_EQ(sh32(NPAD(0) + 0x14), 0);               // Joy-Con colours Ok: left from the device's first, right second
    CHECK_EQ(sh32(NPAD(0) + 0x18), 0xFF112233u);
    CHECK_EQ(sh32(NPAD(0) + 0x20), 0xFF778899u);
    CHECK_EQ(sh32(NPAD(0) + 0x8), 2);                // no full-key colours
    CHECK_EQ(sh32(NPAD(0) + 0x4190), 0xe800);        // ABXY, +, -, d-pad
    tp.s.buttons = PAD_A | PAD_LEFT | PAD_ZL, tp.s.lx = -PAD_STICK_MAX, tp.s.ry = PAD_STICK_MAX;
    tp.s.battery = 1, tp.s.wired = 1;
    npad_tick(0);
    Common e;
    CHECK(newest(0, 0x6c8, &e));                     // the JoyDual lifo
    CHECK_EQ(e.attr, 0x1 | 0x4 | 0x8 | 0x10 | 0x20); // connected, left and right connected and wired
    CHECK_EQ(e.buttons, PAD_A | PAD_LEFT | PAD_ZL | 1ull << 16 | 1ull << 21);   // + left stick left, right stick up
    CHECK_EQ(sh32(NPAD(0) + 0x41a0), 1);             // each Joy-Con's battery
    CHECK_EQ(sh32(NPAD(0) + 0x41a4), 1);
    CHECK_EQ(sh32(NPAD(0) + 0x4190) & 0x38, 0x38);   // powered: dual, left, right
    CHECK_EQ(tp.player, 1);
    // the six-axis sensors of a pair: one per Joy-Con, the right one the device's second
    tp.s.motion_valid = 3, tp.s.motion[0] = (PadMotion){{0, 0, -1}, {0, 0, 0}};
    tp.s.motion[1] = (PadMotion){{0, 0, -1}, {0, 0, 0.5f}};
    hid_npad_six_axis(0x00000005u, 1), hid_npad_six_axis(0x00010005u, 1);
    npad_tick(5 * MS);
    SixAxisState sl, sr;
    CHECK(newest_six(0, 0x2568, &sl) && newest_six(0, 0x2c70, &sr));
    CHECK(sl.gyro[2] == 0.0f && sr.gyro[2] == 0.5f && sl.attributes == 1 && sr.attributes == 1);
    // SetNpadJoyAssignmentModeSingle(No1, left): the right Joy-Con goes to No2; each side's controls on its own npad
    uint32_t to = 0;
    CHECK_EQ(hid_npad_joy_single(0, 0, &to), 1);
    CHECK_EQ(to, 1);
    CHECK_EQ(hid_npad_style(0), 8);                  // JoyLeft
    CHECK_EQ(hid_npad_style(1), 16);                 // JoyRight
    CHECK_EQ(sh32(NPAD(0) + 0x4188), 0x10);
    CHECK_EQ(sh32(NPAD(1) + 0x4188), 0x20);
    CHECK_EQ(sh32(NPAD(0) + 0x4190) & 0xf800, 0xd000);   // SL/SR, -, d-pad
    CHECK_EQ(sh32(NPAD(1) + 0x4190) & 0xf800, 0x3000);   // SL/SR, +
    npad_tick(8 * MS);
    CHECK(newest(0, 0xa18, &e) && e.buttons == (PAD_LEFT | PAD_ZL | 1ull << 16) && e.ry == 0);
    CHECK(newest(1, 0xd68, &e) && e.buttons == (PAD_A | 1ull << 21) && e.lx == 0 && e.ry == PAD_STICK_MAX);
    CHECK_EQ(tp.player, 1);                          // one device: the lower of its players
    // vibration: No2's JoyRight handle reaches the pair's right side
    PadVibration v = {0.5f, 160, 0, 320};
    CHECK_EQ(hid_npad_vibrate(0x00010107u, &v), 1);
    CHECK_EQ(tp.vibrations, 1);
    CHECK(tp.v[1].amp_low == 0.5f);
    CHECK_EQ(hid_npad_vibrate(0x00000105u, &v), 0);  // a JoyDual handle on an npad showing JoyRight: nothing
    CHECK_EQ(hid_npad_merge(0, 0), R_HID(601));
    CHECK_EQ(hid_npad_merge(0, 1), 0);               // joined again: one JoyDual on No1
    CHECK_EQ(hid_npad_style(0), 4);
    CHECK_EQ(hid_npad_style(1), 0);
    npad_tick(12 * MS);
    CHECK(newest(0, 0x6c8, &e) && e.buttons == (PAD_A | PAD_LEFT | PAD_ZL | 1ull << 16 | 1ull << 21));
    npad_device_remove(pair);
    // a lone left Joy-Con: half a JoyDual (Dual), JoyLeft (Single), JoyDual again (Dual)
    npad_test_reset();
    PadDevice *jl = kind_pad("left", &tl, PAD_KIND_JOY_LEFT), *jr = kind_pad("right", &tr, PAD_KIND_JOY_RIGHT);
    npad_device_add(jl, NPAD_JOIN_OWN);
    app_setup();
    CHECK_EQ(hid_npad_style(0), 4);
    CHECK_EQ(sh32(NPAD(0) + 0x4188), 0x10);
    CHECK_EQ(sh32(NPAD(0) + 0x20), 0);               // no right Joy-Con: its colours stay empty
    CHECK_EQ(sh32(NPAD(0) + 0x4190) & 0xf800, 0xc800);   // ABXY, -, d-pad (no +)
    tl.s.buttons = PAD_A | PAD_DOWN;                 // a right-half button from a left Joy-Con cannot be
    npad_tick(0);
    CHECK(newest(0, 0x6c8, &e) && e.buttons == PAD_DOWN && e.attr == (0x1 | 0x4));
    CHECK_EQ(hid_npad_joy_single(0, 0, &to), 0);     // nothing to split: it turns sideways
    CHECK_EQ(hid_npad_style(0), 8);
    hid_npad_joy_dual(0);
    CHECK_EQ(hid_npad_style(0), 4);
    // two single Joy-Cons on two npads merge into one JoyDual; two of one side cannot
    npad_device_add(jr, NPAD_JOIN_OWN);
    CHECK_EQ(hid_npad_style(1), 4);
    TestPad tl2;
    PadDevice *jl2 = kind_pad("left 2", &tl2, PAD_KIND_JOY_LEFT);
    npad_device_add(jl2, NPAD_JOIN_OWN);
    CHECK_EQ(hid_npad_merge(0, 2), R_HID(602));      // two left Joy-Cons
    CHECK_EQ(hid_npad_merge(0, 1), 0);
    CHECK_EQ(hid_npad_style(0), 4);
    CHECK_EQ(sh32(NPAD(0) + 0x4188), 0x30);
    CHECK_EQ(hid_npad_style(1), 0);
    tr.s.buttons = PAD_X;
    npad_tick(4 * MS);
    CHECK(newest(0, 0x6c8, &e) && e.buttons == (PAD_DOWN | PAD_X) && e.attr == (0x1 | 0x4 | 0x10));
    // single again on No1 keeping the right one: the left leaves for the lowest free npad (No2)
    CHECK_EQ(hid_npad_joy_single(0, 1, &to), 1);
    CHECK_EQ(to, 1);
    CHECK_EQ(hid_npad_style(0), 16);
    CHECK_EQ(hid_npad_style(1), 8);
    npad_device_remove(jl), npad_device_remove(jr), npad_device_remove(jl2);
    npad_test_reset();
}

// ---- the controller table: one synthetic device per family (ids and capabilities written here, as SDL would report
// them), each to its row, its npad style, its A button, sensors, vibration, battery and player light
typedef struct {
    GpReading r;
    int player, rumbles, hd;
    uint16_t low, high;
    int hd_side;
} Synth;
static void sy_read(void *ctx, GpReading *out) { *out = ((Synth *)ctx)->r; }
static void sy_rumble(void *ctx, uint16_t low, uint16_t high, uint32_t ms) {
    Synth *s = ctx;
    s->rumbles++, s->low = low, s->high = high;
    (void)ms;
}
static void sy_lights(void *ctx, int player) { ((Synth *)ctx)->player = player; }
static void sy_hd(void *ctx, int side, const PadVibration *v) {
    Synth *s = ctx;
    s->hd++, s->hd_side = side;
    (void)v;
}

typedef struct {
    GpDesc d;
    const char *family;
    PadKind kind;
    int hd;               // the row's controllers take RenHDrum's HD rumble
    uint32_t style;       // the npad's style (the Dual assignment mode)
    uint32_t device_type;
    int a_button;         // the button that is the Switch's A (-1: it has none; GP_DPAD_DOWN is pressed instead)
} FamilyCase;

#define LBL_XBOX {'A', 'B', 'X', 'Y'}
#define LBL_NINTENDO {'B', 'A', 'Y', 'X'}
static const FamilyCase FAMILY_CASES[] = {
    {{"Xbox 360 Controller", 0x045e, 0x028e, GP_TYPE_XBOX360, LBL_XBOX, 0, 1, 0, "045e:028e:n=1", 0}, "Xbox 360", PAD_KIND_FULL, 0, 1, 1, GP_SOUTH},
    {{"Xbox Series X Controller", 0x045e, 0x0b12, GP_TYPE_XBOXONE, LBL_XBOX, 0, 1, 0, "045e:0b12:n=1", 0}, "Xbox One / Series", PAD_KIND_FULL, 1, 1, 1, GP_SOUTH},
    {{"PS3 Controller", 0x054c, 0x0268, GP_TYPE_PS3, {0}, 0, 1, 1, "054c:0268:n=1", 0}, "DualShock 3", PAD_KIND_FULL, 0, 1, 1, GP_EAST},
    {{"PS4 Controller", 0x054c, 0x09cc, GP_TYPE_PS4, {0}, 1, 1, 1, "054c:09cc:n=1", 0}, "DualShock 4", PAD_KIND_FULL, 0, 1, 1, GP_EAST},
    {{"DualSense Wireless Controller", 0x054c, 0x0ce6, GP_TYPE_PS5, {0}, 1, 1, 1, "054c:0ce6:n=1", 0}, "DualSense", PAD_KIND_FULL, 1, 1, 1, GP_EAST},
    {{"DualSense Edge", 0x054c, 0x0df2, GP_TYPE_PS5, {0}, 1, 1, 1, "054c:0df2:n=1", 0}, "DualSense", PAD_KIND_FULL, 1, 1, 1, GP_EAST},
    {{"Nintendo Switch Pro Controller", 0x057e, 0x2009, GP_TYPE_SWITCH_PRO, LBL_NINTENDO, 1, 1, 1, "057e:2009:n=1", 0}, "Switch Pro Controller", PAD_KIND_FULL, 1, 1, 1, GP_EAST},
    {{"Nintendo Switch 2 Pro Controller", 0x057e, 0x2069, GP_TYPE_SWITCH_PRO, LBL_NINTENDO, 1, 1, 1, "057e:2069:n=1", 0}, "Switch 2 Pro Controller", PAD_KIND_FULL, 1, 1, 1, GP_EAST},
    {{"Nintendo Switch Joy-Con (L)", 0x057e, 0x2006, GP_TYPE_JOYCON_LEFT, {0}, 1, 1, 1, "057e:2006:n=1", 0}, "Joy-Con (L)", PAD_KIND_JOY_LEFT, 0, 4, 0x10, -1},
    {{"Nintendo Switch Joy-Con (R)", 0x057e, 0x2007, GP_TYPE_JOYCON_RIGHT, LBL_NINTENDO, 1, 1, 1, "057e:2007:n=1", 0}, "Joy-Con (R)", PAD_KIND_JOY_RIGHT, 0, 4, 0x20, GP_EAST},
    {{"Nintendo Switch Joy-Con Pair", 0x057e, 0x2008, GP_TYPE_JOYCON_PAIR, LBL_NINTENDO, 2, 1, 1, "057e:2008:n=1", 0}, "Joy-Con pair", PAD_KIND_JOY_PAIR, 0, 4, 0x30, GP_EAST},
    {{"Nintendo Switch 2 Joy-Con (L)", 0x057e, 0x2067, GP_TYPE_JOYCON_LEFT, {0}, 1, 1, 1, "057e:2067:n=1", 0}, "Joy-Con 2 (L)", PAD_KIND_JOY_LEFT, 0, 4, 0x10, -1},
    {{"Nintendo Switch 2 Joy-Con (R)", 0x057e, 0x2066, GP_TYPE_JOYCON_RIGHT, LBL_NINTENDO, 1, 1, 1, "057e:2066:n=1", 0}, "Joy-Con 2 (R)", PAD_KIND_JOY_RIGHT, 0, 4, 0x20, GP_EAST},
    {{"Nintendo Switch 2 Joy-Con Pair", 0x057e, 0x2068, GP_TYPE_JOYCON_PAIR, LBL_NINTENDO, 2, 1, 1, "057e:2068:n=1", 0}, "Joy-Con 2 pair", PAD_KIND_JOY_PAIR, 0, 4, 0x30, GP_EAST},
    {{"Steam Deck", 0x28de, 0x1205, GP_TYPE_STEAM, LBL_XBOX, 1, 1, 0, "28de:1205:n=1", 0}, "Steam Deck / Steam Controller", PAD_KIND_FULL, 0, 1, 1, GP_SOUTH},
    {{"USB Gamepad", 0x0079, 0x0006, GP_TYPE_STANDARD, LBL_XBOX, 0, 0, 0, "0079:0006:n=1", 0}, "Generic gamepad", PAD_KIND_FULL, 0, 1, 1, GP_SOUTH},
    {{"GameCube Controller", 0x057e, 0x2073, GP_TYPE_GAMECUBE, {'A', 'X', 'B', 'Y'}, 0, 1, 0, "057e:2073:n=1", 0}, "Generic gamepad", PAD_KIND_FULL, 0, 1, 1, GP_SOUTH},
    {{"Unknown", 0x1234, 0x5678, GP_TYPE_UNKNOWN, {0}, 0, 0, 0, "1234:5678:n=1", 0}, "Generic gamepad", PAD_KIND_FULL, 0, 1, 1, GP_EAST},
};

static void t_families(Cpu *c) {
    (void)c;
    CHECK_EQ(pad_map_hd_families(), HD_SWITCH | HD_DUALSENSE | HD_XBOX);
    int n = (int)(sizeof FAMILY_CASES / sizeof *FAMILY_CASES);
    for (int k = 0; k < n; k++) {
        const FamilyCase *fc = &FAMILY_CASES[k];
        npad_test_reset();
        Synth sy = {.r = {.connected = 1, .battery_percent = 50}};
        GpSource src = {.ctx = &sy, .read = sy_read, .rumble = sy_rumble, .lights = sy_lights};
        PadDevice *d = pad_gamepad_new(&fc->d, &src, GP_FACE_LABEL);
        const GpFamily *f = pad_gamepad_family(d);
        if (strcmp(f->family, fc->family)) printf("    family case %d (%s): row \"%s\"\n", k, fc->d.name, f->family);
        CHECK(!strcmp(f->family, fc->family));
        CHECK(!strcmp(d->id, fc->d.id) && pad_map_choice_valid(d->id));   // the identity a player option names
        CHECK_EQ(d->kind, fc->kind);
        CHECK_EQ(f->hd_rumble != 0, fc->hd);   // RenHDrum's family bit: input-hd-page
        CHECK_EQ(d->sensors, fc->d.sensors);
        CHECK_EQ(d->vibration, fc->d.rumble ? PAD_VIB_RUMBLE : PAD_VIB_NONE);
        CHECK_EQ(d->set_player != NULL, fc->d.player_lights);
        npad_device_add(d, NPAD_JOIN_OWN);
        app_setup();
        CHECK_EQ(hid_npad_style(0), fc->style);
        CHECK_EQ(sh32(NPAD(0) + 0x4188), fc->device_type);
        uint32_t lifo = fc->style == 1 ? 0x28 : 0x6c8;
        // the Switch's A (a left Joy-Con: down on its d-pad), the left stick pushed right, ZR by an analog trigger
        sy.r.raw.buttons = fc->a_button >= 0 ? 1u << fc->a_button : 1u << GP_DPAD_DOWN;
        sy.r.raw.lx = 32767, sy.r.raw.rt = 32767;
        sy.r.motion_valid = 3;
        sy.r.accel[0][1] = 9.80665f, sy.r.gyro[0][1] = 1;   // flat, face up, turning left
        sy.r.accel[1][1] = 9.80665f;
        npad_tick(0);
        Common e;
        uint64_t a = fc->a_button >= 0 ? PAD_A : PAD_DOWN;
        uint64_t zr = fc->kind == PAD_KIND_JOY_LEFT ? 0 : PAD_ZR;   // ZR is a right Joy-Con's
        int32_t lx = fc->kind == PAD_KIND_JOY_RIGHT ? 0 : PAD_STICK_MAX;
        CHECK(newest(0, lifo, &e));
        if (e.buttons != (a | zr | (lx ? 1ull << 18 : 0)) || e.lx != lx)
            printf("    family case %d (%s): buttons %#llx lx %d\n", k, fc->d.name, (unsigned long long)e.buttons, e.lx);
        CHECK_EQ(e.buttons, a | zr | (lx ? 1ull << 18 : 0));
        CHECK_EQ(e.lx, lx);
        // battery 50 %: level 2 where the console reports it for that controller
        CHECK_EQ(sh32(NPAD(0) + (fc->style == 1 ? 0x419c : fc->kind == PAD_KIND_JOY_RIGHT ? 0x41a4 : 0x41a0)), 2);
        CHECK_EQ(sy.player, fc->d.player_lights ? 1 : 0);
        // six-axis: the sensor where the controller has one, else IsConnected clear
        uint32_t six = fc->style == 1 ? 0x00000003u : fc->kind == PAD_KIND_JOY_RIGHT ? 0x00010005u : 0x00000005u;
        hid_npad_six_axis(six, 1);
        npad_tick(5 * MS);
        SixAxisState s;
        CHECK(newest_six(0, fc->style == 1 ? 0x1758 : fc->kind == PAD_KIND_JOY_RIGHT ? 0x2c70 : 0x2568, &s));
        CHECK_EQ(s.attributes, fc->d.sensors ? 1u : 0u);
        if (fc->d.sensors) CHECK(fabsf(s.accel[2] + 1) < 1e-4f && fabsf(s.gyro[2] - 1 / (2 * (float)M_PI)) < 1e-4f);
        // vibration: the game's values on the controller's motors, on the next sample (a low band at 160 Hz: the
        // heavy motor, whichever side sent it; input-rumble)
        PadVibration v = {1, 160, 0, 320};
        uint32_t vh = fc->style == 1 ? 0x00000003u : fc->kind == PAD_KIND_JOY_RIGHT ? 0x00010005u : 0x00000005u;
        CHECK_EQ(hid_npad_vibrate(vh, &v), fc->d.rumble);
        npad_tick(10 * MS);
        CHECK_EQ(sy.rumbles, fc->d.rumble);
        if (fc->d.rumble) CHECK(sy.low == 65535 && sy.high == 0);
        npad_device_remove(d);
        pad_gamepad_free(d);
    }
    // RenHDrum's family bits, and none for a stand-in (Steam Input's virtual DualSense: RenHDrum never takes it)
    GpDesc ds = FAMILY_CASES[4].d, xb = FAMILY_CASES[1].d, x360 = FAMILY_CASES[0].d;
    CHECK(pad_map_hd_engine(&ds) == HD_DUALSENSE && pad_map_hd_engine(&xb) == HD_XBOX && !pad_map_hd_engine(&x360));
    ds.stand_in = 1;
    CHECK_EQ(pad_map_hd_engine(&ds), 0);
    // nor for another maker's pad SDL types as a Switch Pro or a PS5 controller: the bridge takes the ids alone
    GpDesc pro = FAMILY_CASES[6].d, pro2 = FAMILY_CASES[7].d, other = pro, ps5 = FAMILY_CASES[5].d;
    CHECK(pad_map_hd_engine(&pro) == HD_SWITCH && pad_map_hd_engine(&pro2) == HD_SWITCH);
    other.vendor = 0x20d6, other.product = 0xa711;
    CHECK(pad_map_family_of(&other)->hd_rumble == HD_SWITCH && !pad_map_hd_engine(&other));
    CHECK_EQ(pad_map_hd_engine(&ps5), HD_DUALSENSE);
    ps5.vendor = 0x0f0d, ps5.product = 0x0184;
    CHECK_EQ(pad_map_hd_engine(&ps5), 0);
    // face buttons by position: an Xbox pad's south button is the Switch's B
    npad_test_reset();
    Synth sy = {.r = {.connected = 1, .battery_percent = -1}};
    GpSource src = {.ctx = &sy, .read = sy_read, .rumble = sy_rumble};
    PadDevice *d = pad_gamepad_new(&FAMILY_CASES[1].d, &src, GP_FACE_POSITION);
    npad_device_add(d, NPAD_JOIN_OWN);
    app_setup();
    sy.r.raw.buttons = 1u << GP_SOUTH;
    npad_tick(0);
    Common e;
    CHECK(newest(0, 0x28, &e) && e.buttons == PAD_B);
    CHECK_EQ(sh32(NPAD(0) + 0x419c), 4);             // no battery reading: full, as a wired controller
    // a controller that goes away (SDL says not connected): its npad empties
    sy.r.connected = 0;
    npad_tick(4 * MS);
    CHECK_EQ(hid_npad_style(0), 0);
    npad_device_remove(d);
    pad_gamepad_free(d);
    // HD rumble: a source that takes it gets the game's values as they come, on the side they are for, while RenHDrum
    // drives it; let go, the same controller's motors play them
    npad_test_reset();
    sy = (Synth){.r = {.connected = 1, .battery_percent = -1}};
    src = (GpSource){.ctx = &sy, .read = sy_read, .rumble = sy_rumble, .hd = sy_hd};
    d = pad_gamepad_new(&FAMILY_CASES[6].d, &src, GP_FACE_LABEL);
    CHECK_EQ(d->vibration, PAD_VIB_HD);
    CHECK_EQ(pad_gamepad_hd(d), 0);                  // not until RenHDrum takes it
    pad_gamepad_set_hd(d, 1);
    npad_device_add(d, NPAD_JOIN_OWN);
    app_setup();
    PadVibration v = {0.5f, 160, 0.5f, 320};
    CHECK_EQ(hid_npad_vibrate(0x00010003u, &v), 1);
    CHECK_EQ(sy.hd, 1);
    CHECK_EQ(sy.hd_side, 1);
    npad_tick(0);
    CHECK_EQ(sy.rumbles, 0);                         // not as plain rumble too
    pad_gamepad_set_hd(d, 0);
    CHECK_EQ(hid_npad_vibrate(0x00010003u, &v), 1);
    npad_tick(4 * MS);
    CHECK_EQ(sy.hd, 1);
    CHECK(sy.rumbles == 1 && sy.low > 0 && sy.high > 0);
    npad_device_remove(d);
    pad_gamepad_free(d);
    // a source without an HD sink is never switched to it
    sy = (Synth){.r = {.connected = 1}};
    src = (GpSource){.ctx = &sy, .read = sy_read, .rumble = sy_rumble};
    d = pad_gamepad_new(&FAMILY_CASES[6].d, &src, GP_FACE_LABEL);
    pad_gamepad_set_hd(d, 1);
    CHECK(d->vibration == PAD_VIB_RUMBLE && !pad_gamepad_hd(d));
    pad_gamepad_free(d);
    // four players from four families, mixed: each on its own npad in the order they came
    npad_test_reset();
    Synth s4[4];
    PadDevice *d4[4];
    static const int PICK[4] = {0, 4, 6, 10};   // Xbox 360, DualSense, Pro Controller, Joy-Con pair
    for (int k = 0; k < 4; k++) {
        s4[k] = (Synth){.r = {.connected = 1, .battery_percent = -1}};
        GpSource s = {.ctx = &s4[k], .read = sy_read, .rumble = sy_rumble, .lights = sy_lights};
        d4[k] = pad_gamepad_new(&FAMILY_CASES[PICK[k]].d, &s, GP_FACE_LABEL);
        npad_device_add(d4[k], NPAD_JOIN_OWN);
    }
    app_setup();
    CHECK_EQ(hid_npad_style(0), 1);
    CHECK_EQ(hid_npad_style(1), 1);
    CHECK_EQ(hid_npad_style(2), 1);
    CHECK_EQ(hid_npad_style(3), 4);
    npad_tick(0);
    CHECK_EQ(s4[1].player, 2);
    CHECK_EQ(s4[2].player, 3);
    CHECK_EQ(s4[3].player, 4);
    for (int k = 0; k < 4; k++) npad_device_remove(d4[k]), pad_gamepad_free(d4[k]);
    npad_test_reset();
}

// ---- plain rumble (rumble.c, mkw-recomp's mixer): the bands split by frequency, the curve and strength, the timing
static void t_rumble(Cpu *c) {
    (void)c;
    const float K = RUMBLE_STRENGTH / 100.0f;   // the default strength
    // the light motor's share of a band: none at 160 Hz and below, all at 320 Hz and above, log scale between
    CHECK(rumble_light_share(100) == 0 && rumble_light_share(160) == 0);
    CHECK(rumble_light_share(320) == 1 && rumble_light_share(1250) == 1);
    CHECK(fabsf(rumble_light_share(226.27417f) - 0.5f) < 1e-4f);
    // a motor's value: zero or no strength is still; it saturates; curve 1 at 100 % is linear; the curve lifts weak
    // values and the strength scales them (mkw-recomp's probe checks)
    CHECK(rumble_motor(0, 0.6f, 1.3f) == 0 && rumble_motor(0.5f, 0.6f, 0) == 0 && rumble_motor(NAN, 1, 1) == 0);
    CHECK(rumble_motor(1, 0.6f, 3) == 65535 && rumble_motor(5, 1, 1) == 65535);
    CHECK(rumble_motor(0.25f, 1, 1) > 16000 && rumble_motor(0.25f, 1, 1) < 16800);
    CHECK(rumble_motor(0.1f, 0.6f, 1.3f) > rumble_motor(0.1f, 1, 1.3f));
    CHECK(rumble_motor(0.3f, 0.6f, 1.3f) > rumble_motor(0.3f, 0.6f, 1));
    // a weak Switch 2 value (0.05 at 160 Hz) is more than four times what the linear mapping gave it before
    CHECK(rumble_motor(0.05f, RUMBLE_CURVE, K) > 4 * 3277);
    // the mixer: a low band at 160 Hz drives only the heavy motor, a high band at 320 Hz only the light one; two
    // bands on one motor add as energy (0.6 and 0.8: 1); the stronger side drives each motor; a silent side counts not
    PadVibration v[2] = {{0.6f, 160, 0.8f, 160}, {0, 160, 0.3f, 320}};
    int both[2] = {1, 1}, left[2] = {1, 0}, none[2] = {0, 0};
    float heavy, light;
    rumble_mix(v, both, &heavy, &light);
    CHECK(fabsf(heavy - 1) < 1e-5f && fabsf(light - 0.3f) < 1e-5f);
    rumble_mix(v, left, &heavy, &light);
    CHECK(fabsf(heavy - 1) < 1e-5f && light == 0);
    rumble_mix(v, none, &heavy, &light);
    CHECK(heavy == 0 && light == 0);
    v[0] = (PadVibration){0.5f, 226.27417f, 0, 320};   // half way: half the amplitude on each motor
    rumble_mix(v, left, &heavy, &light);
    CHECK(fabsf(heavy - 0.25f) < 1e-4f && fabsf(light - 0.25f) < 1e-4f);
    // the timing, in sampling time: sent at once, unchanged again every 50 ms while it plays (each send lasts
    // 250 ms), a change at most every 10 ms, a stop at once; a side not updated for 250 ms goes silent
    Rumble r = {0};
    uint16_t lo, hi;
    uint32_t ms;
    uint64_t t = 1000 * MS;
    PadVibration on = {0.5f, 160, 0, 320}, more = {0.7f, 160, 0, 320};
    CHECK(!rumble_round(&r, t, 0, &lo, &hi, &ms));           // nothing from the game yet: nothing sent
    rumble_value(&r, 0, &on);
    CHECK(rumble_round(&r, t, 0, &lo, &hi, &ms));
    CHECK(lo == rumble_motor(0.5f, RUMBLE_CURVE, K) && hi == 0 && ms == RUMBLE_SEND_MS);
    rumble_value(&r, 0, &on);
    CHECK(!rumble_round(&r, t + 20 * MS, 0, &lo, &hi, &ms));   // unchanged, 20 ms later
    rumble_value(&r, 0, &on);
    CHECK(rumble_round(&r, t + 52 * MS, 0, &lo, &hi, &ms) && ms == RUMBLE_SEND_MS);   // the refresh
    rumble_value(&r, 0, &more);
    CHECK(!rumble_round(&r, t + 56 * MS, 0, &lo, &hi, &ms));   // changed 4 ms after the last send: waits
    CHECK(rumble_round(&r, t + 64 * MS, 0, &lo, &hi, &ms) && lo == rumble_motor(0.7f, RUMBLE_CURVE, K));
    rumble_value(&r, 0, &(PadVibration){0, 160, 0, 320});
    CHECK(rumble_round(&r, t + 66 * MS, 0, &lo, &hi, &ms) && lo == 0 && hi == 0 && ms == 0);   // a stop at once
    CHECK(!rumble_round(&r, t + 200 * MS, 0, &lo, &hi, &ms));   // still: nothing more
    rumble_value(&r, 1, &on);
    CHECK(rumble_round(&r, t + 300 * MS, 0, &lo, &hi, &ms) && lo > 0);   // the other side, alone
    CHECK(rumble_round(&r, t + 352 * MS, 0, &lo, &hi, &ms) && lo > 0);   // refreshed: not stale yet
    CHECK(rumble_round(&r, t + 551 * MS, 0, &lo, &hi, &ms) && lo == 0 && ms == 0);   // 251 ms without a value
    // quiet (RenHDrum drives the controller): a running rumble stops once, then nothing
    rumble_value(&r, 0, &on);
    CHECK(rumble_round(&r, t + 600 * MS, 0, &lo, &hi, &ms) && lo > 0);
    rumble_value(&r, 0, &on);
    CHECK(rumble_round(&r, t + 604 * MS, 1, &lo, &hi, &ms) && lo == 0 && ms == 0);
    rumble_value(&r, 0, &on);
    CHECK(!rumble_round(&r, t + 700 * MS, 1, &lo, &hi, &ms));
    // a value that is not a number is the console's neutral one
    rumble_value(&r, 0, &(PadVibration){NAN, 160, 0, 320});
    CHECK(!rumble_round(&r, t + 800 * MS, 0, &lo, &hi, &ms));
    // the rumble-strength setting (its applier keeps rumble.c's copy): 0 keeps the motors still, 200 % doubles
    char was[16];
    snprintf(was, sizeof was, "%d", rumble_strength_percent());
    cfg_set("rumble-strength", "0", "self-test");
    CHECK_EQ(rumble_strength_percent(), 0);
    rumble_value(&r, 0, &on);
    CHECK(!rumble_round(&r, t + 900 * MS, 0, &lo, &hi, &ms));
    cfg_set("rumble-strength", "200", "self-test");
    rumble_value(&r, 0, &on);
    CHECK(rumble_round(&r, t + 904 * MS, 0, &lo, &hi, &ms) && lo == rumble_motor(0.5f, RUMBLE_CURVE, 2.0f));
    cfg_set("rumble-strength", was, "self-test");
    CHECK_EQ(rumble_strength_percent(), RUMBLE_STRENGTH);
    // through a controller: the game's value on hid's next round, the motors' values the mixer's
    npad_test_reset();
    Synth sy = {.r = {.connected = 1, .battery_percent = -1}};
    GpSource src = {.ctx = &sy, .read = sy_read, .rumble = sy_rumble};
    PadDevice *d = pad_gamepad_new(&FAMILY_CASES[3].d, &src, GP_FACE_LABEL);   // a DualShock 4
    npad_device_add(d, NPAD_JOIN_OWN);
    app_setup();
    npad_tick(1000 * MS);
    CHECK_EQ(sy.rumbles, 0);
    PadVibration w = {0.05f, 160, 0.2f, 320};
    CHECK_EQ(hid_npad_vibrate(0x00000003u, &w), 1);
    npad_tick(1004 * MS);
    CHECK_EQ(sy.rumbles, 1);
    CHECK_EQ(sy.low, rumble_motor(0.05f, RUMBLE_CURVE, K));
    CHECK_EQ(sy.high, rumble_motor(0.2f, RUMBLE_CURVE, K));
    npad_device_remove(d);
    pad_gamepad_free(d);
    npad_test_reset();
}

// ---- HD rumble's routing (pad_hd.c) through a fake bridge: every player's controller with an engine is RenHDrum's
typedef struct {
    void *attached[8];
    int nattached, attaches, detaches, refuse, enabled, enables;
    void *silent;   // attached, but its engine does not run (a DualSense whose audio is not open yet)
    void *refused;  // this one alone is refused
} FakeBridge;
static int fb_active(void *ctx, void *pad) {
    FakeBridge *b = ctx;
    for (int k = 0; k < b->nattached; k++)
        if (b->attached[k] == pad) return pad != b->silent;
    return 0;
}
static void fb_enable(void *ctx, int on) {
    FakeBridge *b = ctx;
    b->enabled = on, b->enables++;
}
static int fb_attach(void *ctx, void *pad) {
    FakeBridge *b = ctx;
    b->attaches++;
    if (b->refuse || pad == b->refused) return 0;
    CHECK(!fb_active(ctx, pad));   // never given twice
    b->attached[b->nattached++] = pad;
    return fb_active(ctx, pad);
}
static void fb_detach(void *ctx, void *pad) {
    FakeBridge *b = ctx;
    b->detaches++;
    for (int k = 0; k < b->nattached; k++)
        if (b->attached[k] == pad) b->attached[k] = b->attached[--b->nattached];
}

// ---- a wired DualSense's volume: a fake system
static struct { PlatHaptics answer; int finds, holds, releases, there; } fv;   // finds: the outputs a hold raises
static PlatHaptics fv_hold(char *said, size_t cap) {
    fv.holds++;
    snprintf(said, cap, "from 0%%");
    if (fv.answer == PLAT_HAPTICS_HELD) fv.there = fv.finds;
    return fv.answer;
}
static int fv_held(void) { return fv.there; }
static void fv_release(void) { fv.releases++, fv.there = 0; }

static void t_hd_volume(Cpu *c) {
    (void)c;
    static const HdVolume v = {fv_hold, fv_held, fv_release};
    uint64_t t = 5000 * MS;
    pad_hd_volume_pump(t);
    CHECK_EQ(fv.holds, 0);          // no wired DualSense: nothing is touched
    pad_hd_volume_start(&v);
    pad_hd_volume_pump(t);
    pad_hd_volume_pump(t + 500 * MS);
    CHECK_EQ(fv.holds, 1);          // not there yet: looked for again after a second
    fv.answer = PLAT_HAPTICS_HELD, fv.finds = 1;
    pad_hd_volume_pump(t += 1000 * MS);
    CHECK_EQ(fv.holds, 2);
    pad_hd_volume_pump(t += 2000 * MS);
    CHECK_EQ(fv.holds, 2);          // held and there
    fv.there = 0;
    pad_hd_volume_pump(t += 2000 * MS);
    CHECK_EQ(fv.holds, 3);          // gone: looked for again
    // a second DualSense: its output is looked for though the first is held, and one leaving gives nothing back yet
    pad_hd_volume_start(&v);
    fv.answer = PLAT_HAPTICS_NONE;
    pad_hd_volume_pump(t += 1000 * MS);
    CHECK_EQ(fv.holds, 4);
    fv.answer = PLAT_HAPTICS_HELD, fv.finds = 2;
    pad_hd_volume_pump(t += 1000 * MS);
    CHECK_EQ(fv.holds, 5);
    pad_hd_volume_pump(t += 2000 * MS);
    CHECK_EQ(fv.holds, 5);
    pad_hd_volume_stop();
    CHECK_EQ(fv.releases, 0);
    pad_hd_volume_pump(t += 2000 * MS);
    CHECK_EQ(fv.holds, 5);
    pad_hd_volume_stop();
    pad_hd_volume_stop();
    CHECK_EQ(fv.releases, 1);
    pad_hd_volume_pump(t += 5000 * MS);
    CHECK_EQ(fv.holds, 5);
    // the player's default output: asked once, never released; none at all: 30 tries
    fv.answer = PLAT_HAPTICS_DEFAULT;
    pad_hd_volume_start(&v);
    for (int k = 0; k < 40; k++) pad_hd_volume_pump(t += 2000 * MS);
    CHECK_EQ(fv.holds, 6);
    pad_hd_volume_stop();
    fv.answer = PLAT_HAPTICS_NONE;
    pad_hd_volume_start(&v);
    for (int k = 0; k < 40; k++) pad_hd_volume_pump(t += 2000 * MS);
    CHECK_EQ(fv.holds, 36);
    pad_hd_volume_stop();
    CHECK_EQ(fv.releases, 1);
}

// What one value for npad No(i + 1) reached: 1 HD rumble on pad k alone, 0 its motors alone, -1 neither or both.
#define HD_PADS 5
static int hd_reached(Synth sy[HD_PADS], int i, int k, float amp, uint64_t *t) {
    int hd[HD_PADS], motors = sy[k].rumbles;
    for (int o = 0; o < HD_PADS; o++) hd[o] = sy[o].hd;
    CHECK_EQ(hid_npad_vibrate((uint32_t)i << 8 | 0x3u, &(PadVibration){amp, 160, amp, 320}), 1);
    npad_tick(*t += 100 * MS);
    for (int o = 0; o < HD_PADS; o++)
        if (o != k) CHECK_EQ(sy[o].hd, hd[o]);   // nobody else's controller
    // (a zero is the motors stopping as RenHDrum takes a controller that was rumbling)
    int played = sy[k].hd - hd[k], rumbled = sy[k].rumbles > motors && (sy[k].low || sy[k].high);
    return played == 1 && !rumbled ? 1 : !played && rumbled ? 0 : -1;
}

static void t_hd_routing(Cpu *c) {
    (void)c;
    npad_test_reset();
    FakeBridge fb = {0};
    pad_hd_start(&(HdBridge){.ctx = &fb, .attach = fb_attach, .detach = fb_detach, .enable = fb_enable,
                             .active = fb_active});
    // a DualSense, a DualSense Edge (an engine each), two Switch Pro Controllers (one engine for both), an Xbox 360
    // pad (none), as players 1 to 5; the pads' handles are the Synths
    Synth sy[HD_PADS];
    PadDevice *d[HD_PADS];
    static const int PICK[HD_PADS] = {4, 5, 6, 6, 0};
    static const uint32_t IDS[HD_PADS] = {0, 1, 2, 3, 4};
    for (int k = 0; k < HD_PADS; k++) {
        sy[k] = (Synth){.r = {.connected = 1, .battery_percent = -1}};
        GpSource s = {.ctx = &sy[k], .read = sy_read, .rumble = sy_rumble, .lights = sy_lights};
        if (FAMILY_CASES[PICK[k]].hd) s.hd = sy_hd;
        d[k] = pad_gamepad_new(&FAMILY_CASES[PICK[k]].d, &s, GP_FACE_LABEL);
        npad_device_add(d[k], NPAD_JOIN_OWN);
        if (s.hd) pad_hd_add(d[k], &sy[k]);
    }
    hid_npad_set_styles(0x1f);
    hid_npad_set_ids(IDS, HD_PADS);
    hid_npad_activate();
    uint64_t t = 1000 * MS;
    pad_hd_update(t);
    // each player's own values, on RenHDrum or on the motors and never on both; the second Pro is not even offered
    CHECK(pad_hd_driven() == d[0] && fb.nattached == 3 && fb.attaches == 3);
    CHECK_EQ(hd_reached(sy, 0, 0, 0.4f, &t), 1);
    CHECK_EQ(hd_reached(sy, 1, 1, 0.4f, &t), 1);
    CHECK_EQ(hd_reached(sy, 2, 2, 0.4f, &t), 1);
    CHECK_EQ(hd_reached(sy, 3, 3, 0.4f, &t), 0);
    CHECK_EQ(hd_reached(sy, 4, 4, 0.4f, &t), 0);
    pad_hd_update(t);
    CHECK_EQ(fb.attaches, 3);                        // nothing changed: nothing done
    // players 3 and 4 swap: the Pro's engine goes to the one who is player 3 now
    CHECK_EQ(hid_npad_swap(2, 3), 0);
    pad_hd_update(t);
    CHECK(fb.nattached == 3 && !pad_gamepad_hd(d[2]) && pad_gamepad_hd(d[3]));
    CHECK_EQ(hd_reached(sy, 2, 3, 0.5f, &t), 1);
    CHECK_EQ(hd_reached(sy, 3, 2, 0.5f, &t), 0);
    // the two DualSenses swap: each follows its player, no engine moves
    int attaches = fb.attaches;
    CHECK_EQ(hid_npad_swap(0, 1), 0);
    pad_hd_update(t);
    CHECK(fb.attaches == attaches && pad_hd_driven() == d[1]);
    CHECK_EQ(hd_reached(sy, 0, 1, 0.6f, &t), 1);
    CHECK_EQ(hd_reached(sy, 1, 0, 0.6f, &t), 1);
    // player 3 leaves: the engine is free for the other Pro
    npad_device_remove(d[3]);
    pad_hd_remove(d[3]);
    pad_hd_update(t);
    CHECK(fb.nattached == 3 && pad_gamepad_hd(d[2]));
    CHECK_EQ(hd_reached(sy, 3, 2, 0.7f, &t), 1);
    // it joins again, on No3, the lowest free one: it takes the engine back
    npad_device_add(d[3], NPAD_JOIN_OWN);
    pad_hd_add(d[3], &sy[3]);
    pad_hd_update(t);
    CHECK(fb.nattached == 3 && pad_gamepad_hd(d[3]) && !pad_gamepad_hd(d[2]));
    // a DualSense whose engine stops by itself goes to its motors within half a second, and back when it runs again
    fb.silent = &sy[0];
    pad_hd_update(t += 500 * MS);
    CHECK_EQ(hd_reached(sy, 1, 0, 0.8f, &t), 0);
    CHECK_EQ(hd_reached(sy, 0, 1, 0.8f, &t), 1);
    fb.silent = NULL;
    pad_hd_update(t += 500 * MS);
    CHECK_EQ(hd_reached(sy, 1, 0, 0.9f, &t), 1);
    // an option changed: asked at the next round, not half a second later
    pad_hd_update(t);
    fb.silent = &sy[0], pad_hd_recheck();
    pad_hd_update(t);
    CHECK(!pad_gamepad_hd(d[0]));
    fb.silent = NULL, pad_hd_recheck();
    pad_hd_update(t);
    CHECK(pad_gamepad_hd(d[0]));
    // a bridge that refuses a controller leaves it on its motors
    fb.refuse = 1;
    CHECK_EQ(hid_npad_swap(2, 3), 0);
    pad_hd_update(t);
    CHECK(!pad_gamepad_hd(d[2]) && !pad_gamepad_hd(d[3]) && fb.nattached == 2);
    CHECK_EQ(hd_reached(sy, 2, 2, 0.4f, &t), 0);
    fb.refuse = 0;
    CHECK_EQ(hid_npad_swap(2, 3), 0);
    pad_hd_update(t);
    CHECK(pad_gamepad_hd(d[3]) && fb.nattached == 3);
    // the engine is only held by a controller the bridge plays: player 3's Pro refused, player 4's gets it, and nothing
    // is asked again each round; when an option changes the first one is offered again
    fb.refused = &sy[3];
    CHECK_EQ(hid_npad_swap(2, 3), 0);
    pad_hd_update(t);
    CHECK_EQ(hid_npad_swap(2, 3), 0);
    pad_hd_update(t);
    CHECK(!pad_gamepad_hd(d[3]) && pad_gamepad_hd(d[2]) && fb.nattached == 3);
    CHECK_EQ(hd_reached(sy, 3, 2, 0.6f, &t), 1);
    CHECK_EQ(hd_reached(sy, 2, 3, 0.6f, &t), 0);
    pad_hd_update(t);
    attaches = fb.attaches;
    pad_hd_update(t += 500 * MS);
    CHECK(fb.attaches == attaches && pad_gamepad_hd(d[2]));
    fb.refused = NULL, pad_hd_recheck();
    pad_hd_update(t);
    CHECK(pad_gamepad_hd(d[3]) && !pad_gamepad_hd(d[2]) && fb.nattached == 3);
    // a value the bridge did not take: asked at the next round, not half a second later. The DualSense's motors play;
    // the Pro's engine goes to the other Pro
    fb.silent = &sy[0];
    pad_hd_update(t);
    CHECK(pad_gamepad_hd(d[0]));   // not known yet
    pad_hd_dropped();
    pad_hd_update(t);
    CHECK(!pad_gamepad_hd(d[0]) && pad_gamepad_hd(d[1]));
    fb.silent = &sy[3], pad_hd_dropped();
    pad_hd_update(t), pad_hd_update(t);
    CHECK(pad_gamepad_hd(d[0]) && !pad_gamepad_hd(d[3]) && pad_gamepad_hd(d[2]));
    fb.silent = NULL, pad_hd_recheck();
    pad_hd_update(t);
    CHECK(pad_gamepad_hd(d[3]) && fb.nattached == 3);
    // the switches, live: hd-rumble off lets every controller go and turns the bridge off (their motors play), on
    // takes them again; vibration off also silences every controller at once (its motors at the next round, RenHDrum's
    // sink a neutral value) and lets nothing through
    CHECK_EQ(fb.enabled, 0);   // never called: the bridge was started on (the run sets it before rh_load)
    cfg_set("hd-rumble", "0", "self-test");
    pad_hd_update(t);
    CHECK(fb.enables == 1 && !fb.enabled && pad_hd_driven() == NULL && fb.nattached == 0);
    for (int k = 0; k < HD_PADS; k++) CHECK(!pad_gamepad_hd(d[k]));
    CHECK_EQ(hd_reached(sy, 0, 1, 0.3f, &t), 0);
    cfg_set("hd-rumble", "1", "self-test");
    pad_hd_update(t);
    CHECK(fb.enables == 2 && fb.enabled && fb.nattached == 3 && pad_gamepad_hd(d[1]));
    CHECK_EQ(hd_reached(sy, 4, 4, 0.5f, &t), 0);
    int hd0 = sy[0].hd, hd1 = sy[1].hd;
    cfg_set("vibration", "0", "self-test");
    CHECK(sy[0].hd == hd0 + 2 && sy[1].hd == hd1 + 2);   // RenHDrum's sink: the neutral value on both sides
    npad_tick(t += 4 * MS);
    CHECK(sy[4].low == 0 && sy[4].high == 0);            // the motors stopped at the next round
    pad_hd_update(t);
    CHECK(!fb.enabled && pad_hd_driven() == NULL);
    CHECK_EQ(hid_npad_vibrate(0x00000003u, &(PadVibration){0.4f, 160, 0.4f, 320}), 0);   // held back
    cfg_set("vibration", "1", "self-test");
    pad_hd_update(t);
    CHECK(fb.enabled && fb.enables == 4 && fb.nattached == 3);
    pad_hd_stop();   // the bridge stopping (at exit) lets them go
    CHECK(pad_hd_driven() == NULL && fb.nattached == 0 && !pad_gamepad_hd(d[1]));
    for (int k = 0; k < HD_PADS; k++) npad_device_remove(d[k]), pad_gamepad_free(d[k]);
    npad_test_reset();
}

// ---- HD rumble's page (pad_hd_page.c) over a fake RenHDrum option table: what is shown, values changed only on the
// gamepads thread's round, the reset, the test vibration on player 1's controller, the controller in use
static const HdOption FAKE_OPTS[] = {
    {"enable_hd_rumble", "HD Rumble", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 15, 0, 0, -1, 0},
    {"switch_bt_mode", "Bluetooth mode", "", "Detailed (5 ms)|Compatible", HD_OPT_CHOICE, 0, 1, 1, 0, 1, 0, 2, -1, 0},
    {"dualsense_haptics", "Haptics", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 2, 0, 0, -1, 0},
    {"dualsense_hd_triggers", "HD Triggers", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 2, 0, 0, 2, HD_OPT_NEEDS_GAME_LAYER},
    {"dualsense_volume", "Strength", "", "", HD_OPT_INT, 10, 100, 5, 100, 2, 0, 0, 2, 0},
    {"dualsense_game_sounds", "Game sounds", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 2, 0, 0, 2, HD_OPT_NEEDS_GAME_AUDIO},
    {"gain", "Intensity", "", "", HD_OPT_INT, 25, 1000, 5, 100, 63, 1, 0, -1, 0},   // all: DualShock 4, Flydigi too
    {"dualsense_hd_haptics", "HD Haptics+", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 2, 0, 0, 2, 0},
    {"old_strength", "An older row", "", "", HD_OPT_INT, 0, 3, 1, 3, 2, 0, 0, -1, HD_OPT_LEGACY},
    {"ds4_enabled", "HD Rumble on DualShock 4", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 16, 0, 0, -1, 0},
    {"xbox_reactive_triggers", "Reactive triggers", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 4, 0, 0, -1, 0},
    {"trigger_strength", "Trigger strength", "", "", HD_OPT_INT, 0, 125, 25, 100, 2 | 4 | 32, 0, 0, -1, 0},
    {"trigger_sensitivity", "Trigger sensitivity", "", "Low|Normal|High", HD_OPT_CHOICE, 0, 2, 1, 1, 2 | 4 | 32, 1, 0, 11, 0},
    {"dualsense_game_sounds_volume", "Speaker volume", "", "", HD_OPT_INT, 0, 200, 10, 100, 2, 0, 0, 5, HD_OPT_NEEDS_GAME_AUDIO},
    {"dualsense_speaker_taps", "Speaker taps", "", "", HD_OPT_BOOL, 0, 1, 1, 1, 2, 0, 0, 7, 0},
    {"dualsense_speaker_taps_volume", "Taps volume", "", "", HD_OPT_INT, 0, 100, 10, 60, 2, 0, 0, 14, 0},
};
#define FAKE_N ((int)(sizeof FAKE_OPTS / sizeof *FAKE_OPTS))
typedef struct {
    int value[FAKE_N], sets, resets, tests;
} FakeOpts;
static int fo_find(const char *key) {
    for (int i = 0; i < FAKE_N; i++)
        if (!strcmp(FAKE_OPTS[i].key, key)) return i;
    return -1;
}
static int fo_count(void *ctx) { (void)ctx; return FAKE_N; }
static int fo_at(void *ctx, int i, HdOption *o) {
    (void)ctx;
    if (i < 0 || i >= FAKE_N) return 0;
    *o = FAKE_OPTS[i];
    return 1;
}
static int fo_get(void *ctx, const char *key, int *v) {
    int i = fo_find(key);
    return i >= 0 ? (*v = ((FakeOpts *)ctx)->value[i], 1) : 0;
}
static int fo_set(void *ctx, const char *key, int v) {
    FakeOpts *f = ctx;
    int i = fo_find(key);
    if (i < 0) return 0;
    f->value[i] = v < FAKE_OPTS[i].min ? FAKE_OPTS[i].min : v > FAKE_OPTS[i].max ? FAKE_OPTS[i].max : v;
    f->sets++;
    return 1;
}
static void fo_reset(void *ctx) {
    FakeOpts *f = ctx;
    for (int i = 0; i < FAKE_N; i++) f->value[i] = FAKE_OPTS[i].def;
    f->resets++;
}
static void fo_status(void *ctx, char *out, size_t cap) { (void)ctx, snprintf(out, cap, "Connected: DualSense (USB), HD Rumble"); }
static int fo_demo(void *ctx, uint32_t t, PadVibration *l, PadVibration *r) {   // RenHDrum's QUICK_PING's shape
    (void)ctx;
    PadVibration tap = {0.6f, 160, 0.6f, 320}, rest = {0, 160, 0, 320};
    *l = t < 150 ? tap : rest, *r = t >= 300 && t < 450 ? tap : rest;
    return t < 450;
}

static void fo_test(void *ctx) { ((FakeOpts *)ctx)->tests++; }

static void t_hd_page(Cpu *c) {
    (void)c;
    npad_test_reset();
    FakeOpts fo = {0};
    for (int i = 0; i < FAKE_N; i++) fo.value[i] = FAKE_OPTS[i].def;
    HdOptionsSource src = {.ctx = &fo, .count = fo_count, .at = fo_at, .get = fo_get, .set = fo_set,
                           .reset = fo_reset, .status = fo_status, .demo = fo_demo, .test = fo_test,
                           .version = 0x000901};
    // a player's renhdrum.ini is there: HD Haptics+ on stays on; only the speaker's own clicks go off, and the game's
    // sounds on
    const int plus = fo_find("dualsense_hd_haptics"), taps = fo_find("dualsense_speaker_taps");
    const int sounds = fo_find("dualsense_game_sounds");
    fo.value[sounds] = 0;
    pad_hd_page_start(&src);
    CHECK(fo.sets == 2 && fo.value[plus] == 1 && !fo.value[taps] && fo.value[sounds] == 1);
    pad_hd_page_stop();
    // the first run: this game's defaults are written, and only those
    src.fresh = 1, fo.sets = 0, fo.value[taps] = 1;
    pad_hd_page_start(&src);
    CHECK(fo.sets == 2 && fo.value[plus] == 0 && !fo.value[taps]);
    // shown: everything but the host's own switch, the rows needing a game layer or the game's sounds, a replaced row,
    // a row of a family RenHDrum gets no controller of, and the reactive triggers
    CHECK_EQ(pad_hd_page_count(), 8);
    CHECK(pad_hd_page_index("enable_hd_rumble") < 0 && pad_hd_page_index("dualsense_hd_triggers") < 0 &&
          pad_hd_page_index("dualsense_game_sounds") < 0 && pad_hd_page_index("dualsense_speaker_taps") < 0 &&
          pad_hd_page_index("dualsense_speaker_taps_volume") < 0 && pad_hd_page_index("old_strength") < 0 &&
          pad_hd_page_index("ds4_enabled") < 0 && pad_hd_page_index("xbox_reactive_triggers") < 0);
    int hap = pad_hd_page_index("dualsense_haptics"), vol = pad_hd_page_index("dualsense_volume");
    HdOption o;
    CHECK(pad_hd_page_option(vol, &o) && o.requires == hap);   // its requirement as a shown index
    // this game's choices: HD Haptics+ off by default; the triggers' rows the DualSense's alone, under it
    int hdp = pad_hd_page_index("dualsense_hd_haptics"), str = pad_hd_page_index("trigger_strength");
    CHECK(pad_hd_page_option(hdp, &o) && o.def == 0 && o.requires == hap);
    CHECK(pad_hd_page_option(str, &o) && o.devices == HD_DUALSENSE && o.requires == hdp && o.def == 100);
    CHECK(pad_hd_page_option(pad_hd_page_index("trigger_sensitivity"), &o) && o.devices == HD_DUALSENSE &&
          o.requires == str);
    CHECK(pad_hd_page_option(pad_hd_page_index("dualsense_game_sounds_volume"), &o) && o.requires == hdp);   // the hits' sounds
    CHECK(pad_hd_page_version() == 0x000901);
    char status[96];
    pad_hd_page_status(status, sizeof status);
    CHECK(!strcmp(status, "Connected: DualSense (USB), HD Rumble"));
    // a change waits for the gamepads thread's round; the core clamps it
    int v = 0;
    pad_hd_page_set(vol, 5);
    CHECK(pad_hd_page_get(vol, &v) && v == 100 && fo.sets == 2);
    pad_hd_page_pump(1000 * MS);
    CHECK(pad_hd_page_get(vol, &v) && v == 10 && fo.sets == 3);
    // the player turns HD Haptics+ on; the reset goes back to RenHDrum's values and this game's own default
    pad_hd_page_set(hdp, 1);
    pad_hd_page_pump(1001 * MS);
    CHECK(fo.value[plus] == 1);
    pad_hd_page_reset();
    pad_hd_page_pump(1002 * MS);
    CHECK(fo.resets == 1 && pad_hd_page_get(vol, &v) && v == 100 && fo.value[plus] == 0 && !fo.value[taps]);
    // the controller in use: the one RenHDrum plays (a DualSense by cable), as of the last round
    FakeBridge fb = {0};
    pad_hd_start(&(HdBridge){.ctx = &fb, .attach = fb_attach, .detach = fb_detach, .enable = fb_enable});
    Synth sy = {.r = {.connected = 1, .wired = 1, .battery_percent = -1}};
    PadDevice *d = pad_gamepad_new(&FAMILY_CASES[4].d, &(GpSource){.ctx = &sy, .read = sy_read, .rumble = sy_rumble,
                                                                     .hd = sy_hd}, GP_FACE_LABEL);
    npad_device_add(d, NPAD_JOIN_OWN);
    pad_hd_add(d, &sy);
    app_setup();
    npad_tick(1004 * MS);   // its reading: wired
    pad_hd_update(1004 * MS);
    unsigned fam;
    int link;
    CHECK(!pad_hd_page_in_use(&fam, &link));   // not until the page's round
    pad_hd_page_pump(1006 * MS);
    CHECK(pad_hd_page_in_use(&fam, &link) && fam == HD_DUALSENSE && link == HD_LINK_USB);
    // the test vibration: the pattern's taps on player 1's controller (RenHDrum's sink here), then the neutral value
    CHECK_EQ(pad_hd_page_test(), 1);
    int hd0 = sy.hd;
    pad_hd_page_pump(2000 * MS);   // t 0: the left tap
    CHECK(sy.hd == hd0 + 2 && sy.hd_side == 1);
    CHECK_EQ(fo.tests, 1);         // and the triggers' own pulse, asked for once
    pad_hd_page_pump(2500 * MS);   // t 500: the end, the neutral value
    CHECK_EQ(sy.hd, hd0 + 4);
    pad_hd_page_pump(2600 * MS);
    CHECK_EQ(sy.hd, hd0 + 4);      // nothing more
    pad_hd_stop();
    pad_hd_page_stop();
    CHECK_EQ(pad_hd_page_count(), 0);
    npad_device_remove(d);
    pad_gamepad_free(d);
    npad_test_reset();
}

static IpcRequest in(const void *data, uint32_t n) { return (IpcRequest){.in = data, .in_size = n}; }

// ---- the hid service's commands
static void t_hid_service(Cpu *c) {
    npad_test_reset();
    IpcObject *hid = hid_new();
    IpcResponse rs;
    IpcRequest rq = {0};
    uint64_t aruid = 0x81;
    rq = in(&aruid, 8);
    CHECK_EQ(st_call(hid, 0, &rq, &rs), 0);   // CreateAppletResource
    CHECK_EQ(rs.nobjects, 1);
    IpcObject *ar = rs.objects[0];
    CHECK_EQ(st_call(ar, 0, &rq, &rs), 0);    // GetSharedMemoryHandle
    CHECK_EQ(rs.ncopy, 1);
    st_svc(c, 0x16, 1, (uint64_t)rs.copy[0]);
    ipc_object_unref(ar);
    static const uint32_t QUIET[] = {1, 11, 21, 31, 103, 109};       // activations: nothing to answer
    for (unsigned i = 0; i < sizeof QUIET / sizeof *QUIET; i++) CHECK_EQ(st_call(hid, QUIET[i], &rq, &rs), 0);
    // the npads activated: the npad condition holds the hold type, valid (the controller applet's fronts read it)
    CHECK_EQ(st_call(hid, 121, &rq, &rs), 0);
    CHECK_EQ(sh32(0x3e208), rs.out[0]);
    uint8_t valid = 0;
    hid_shmem_read(0x3e20c, &valid, 1);
    CHECK_EQ(valid, 1);
    uint32_t styles[4] = {0x1f, 0, 0x81, 0};
    rq = in(styles, 16);
    CHECK_EQ(st_call(hid, 100, &rq, &rs), 0);       // SetSupportedNpadStyleSet
    rq = in(&aruid, 8);
    CHECK_EQ(st_call(hid, 101, &rq, &rs), 0);       // GetSupportedNpadStyleSet
    CHECK_EQ(rs.out_size, 4);
    CHECK_EQ(((uint32_t *)(void *)rs.out)[0], 0x1f);
    uint32_t *ids = (uint32_t *)(uintptr_t)st_alloc(0x1000);
    ids[0] = 0, ids[1] = 1, ids[2] = 0x20;
    rq = in(&aruid, 8);
    rq.x[0] = (IpcBuf){(uint64_t)(uintptr_t)ids, 12}, rq.x_index[0] = 0, rq.nx = 1;
    CHECK_EQ(st_call(hid, 102, &rq, &rs), 0);       // SetSupportedNpadIdType through its X buffer
    TestPad tp, tp2;
    PadDevice *d = test_pad("pad 1", &tp), *d2 = test_pad("pad 2", &tp2);
    npad_device_add(d, NPAD_JOIN_OWN);
    CHECK_EQ(hid_npad_style(0), 1);
    uint32_t vib[2] = {0x00000003u, 0};             // full key, npad No1, device 0
    rq = in(vib, 8);
    CHECK_EQ(st_call(hid, 200, &rq, &rs), 0);       // GetVibrationDeviceInfo
    CHECK_EQ(rs.out_size, 8);
    CHECK_EQ(((uint32_t *)(void *)rs.out)[0], 1);   // linear resonant actuator
    CHECK_EQ(((uint32_t *)(void *)rs.out)[1], 1);   // left
    vib[0] = 0x00010003u;
    CHECK_EQ(st_call(hid, 200, &rq, &rs), 0);
    CHECK_EQ(((uint32_t *)(void *)rs.out)[1], 2);   // right
    CHECK_EQ(st_call(hid, 211, &rq, &rs), 0);       // IsVibrationDeviceMounted: No1 has a Pro Controller
    CHECK_EQ(rs.out[0], 1);
    vib[0] = 0x00010004u;                           // its Handheld handle: no Handheld controller
    CHECK_EQ(st_call(hid, 211, &rq, &rs), 0);
    CHECK_EQ(rs.out[0], 0);
    vib[0] = 0x00000103u;                           // No2: nobody
    CHECK_EQ(st_call(hid, 211, &rq, &rs), 0);
    CHECK_EQ(rs.out[0], 0);
    vib[0] = 0x00000109u;                           // style index 9: no such handle
    CHECK_EQ(st_call(hid, 200, &rq, &rs), R_INVALID_ARGUMENT);
    // vibration values reach the controller on the handle's npad: one (201), several (206, 214)
    struct { uint32_t h; float v[4]; uint32_t pad; uint64_t aruid; } one = {0x00010003u, {0.5f, 160, 0.25f, 320}, 0, 0x81};
    rq = in(&one, sizeof one);
    CHECK_EQ(st_call(hid, 201, &rq, &rs), 0);
    CHECK_EQ(tp.vibrations, 1);
    CHECK(tp.v[1].amp_low == 0.5f && tp.v[1].freq_low == 160 && tp.v[1].amp_high == 0.25f && tp.v[1].freq_high == 320);
    uint32_t *hs = (uint32_t *)(uintptr_t)st_alloc(0x1000);
    float *vs = (float *)(uintptr_t)st_alloc(0x1000);
    hs[0] = 0x00000003u, hs[1] = 0x00010003u, hs[2] = 0x00000103u;   // No1 left and right, No2 left (nobody)
    for (int k = 0; k < 12; k++) vs[k] = (float)(k + 1);
    uint64_t in214[3] = {aruid, 2, 0};
    rq = in(in214, 24);
    rq.x[0] = (IpcBuf){(uint64_t)(uintptr_t)hs, 12}, rq.x[1] = (IpcBuf){(uint64_t)(uintptr_t)vs, 48};
    rq.x_index[0] = 0, rq.x_index[1] = 1, rq.nx = 2;
    for (uint32_t cmd = 206; cmd <= 214; cmd += 8) {
        tp.vibrations = 0;
        CHECK_EQ(st_call(hid, cmd, &rq, &rs), 0);
        CHECK_EQ(tp.vibrations, 2);
        CHECK(tp.v[0].amp_low == 1 && tp.v[0].freq_high == 4 && tp.v[1].amp_low == 5 && tp.v[1].freq_high == 8);
    }
    rq.x[1].size = 32;                              // a value short
    CHECK_EQ(st_call(hid, 214, &rq, &rs), R_INVALID_ARGUMENT);
    cfg_set("vibration", "0", "self-test");         // vibration off: nothing reaches the controller
    tp.vibrations = 0;
    rq = in(&one, sizeof one);
    CHECK_EQ(st_call(hid, 201, &rq, &rs), 0);
    CHECK_EQ(tp.vibrations, 0);
    cfg_set("vibration", "1", "self-test");
    // the six-axis sensor commands
    uint32_t sensor[4] = {0x00000003u, 0, 0x81, 0};
    rq = in(sensor, 16);
    CHECK_EQ(st_call(hid, 66, &rq, &rs), 0);        // StartSixAxisSensor
    tp.s.motion_valid = 1, tp.s.motion[0] = (PadMotion){{0, 0, -1}, {0, 0, 0}};
    npad_tick(0);
    SixAxisState s;
    CHECK(newest_six(0, 0x1758, &s) && s.sampling == 1);
    CHECK_EQ(st_call(hid, 67, &rq, &rs), 0);        // StopSixAxisSensor
    npad_tick(10 * MS);
    CHECK(newest_six(0, 0x1758, &s) && s.sampling == 1);
    sensor[1] = 1;                                  // SetGyroscopeZeroDriftMode(Standard)
    CHECK_EQ(st_call(hid, 79, &rq, &rs), 0);
    sensor[1] = 3;
    CHECK_EQ(st_call(hid, 79, &rq, &rs), R_INVALID_ARGUMENT);
    sensor[0] = 0x00000002u;                        // style index 2: no six-axis sensor handle
    CHECK_EQ(st_call(hid, 66, &rq, &rs), R_INVALID_ARGUMENT);
    // npads: assignment modes, swap, merge, disconnect
    uint64_t mode[2] = {aruid, 2};
    rq = in(mode, 16);
    CHECK_EQ(st_call(hid, 128, &rq, &rs), 0);       // SetNpadHandheldActivationMode(None)
    rq = in(&aruid, 8);
    CHECK_EQ(st_call(hid, 129, &rq, &rs), 0);
    CHECK_EQ(rs.out[0], 2);
    mode[1] = 5;
    rq = in(mode, 16);
    CHECK_EQ(st_call(hid, 128, &rq, &rs), R_INVALID_ARGUMENT);
    uint32_t bad[4] = {0x11, 0, 0x81, 0};
    rq = in(bad, 16);
    CHECK_EQ(st_call(hid, 124, &rq, &rs), R_INVALID_ARGUMENT);   // npad id 0x11 is none
    uint32_t no1[6] = {0, 0, 0x81, 0, 0, 0};       // No1, aruid, device type 0 (left)
    rq = in(no1, 24);
    for (uint32_t cmd = 122; cmd <= 124; cmd++) CHECK_EQ(st_call(hid, cmd, &rq, &rs), 0);   // assignment modes
    CHECK_EQ(st_call(hid, 133, &rq, &rs), 0);       // ...SingleWithDestination: a Pro Controller, nothing moves
    CHECK_EQ(rs.out_size, 8);
    CHECK_EQ(((uint32_t *)(void *)rs.out)[0], 0);
    no1[4] = 2;                                     // device type 2: none
    CHECK_EQ(st_call(hid, 123, &rq, &rs), R_INVALID_ARGUMENT);
    rq = in(no1, 16);
    CHECK_EQ(st_call(hid, 123, &rq, &rs), R_INVALID_ARGUMENT);   // no device type
    CHECK_EQ(st_call(hid, 124, &rq, &rs), 0);       // Dual again (No1)
    npad_device_add(d2, NPAD_JOIN_OWN);
    CHECK_EQ(hid_npad_style(1), 1);
    uint32_t pair[4] = {0, 1, 0x81, 0};
    rq = in(pair, 16);
    tp.s.buttons = PAD_A, tp2.s.buttons = PAD_B;
    CHECK_EQ(st_call(hid, 130, &rq, &rs), 0);       // SwapNpadAssignment(No1, No2)
    npad_tick(20 * MS);
    Common e;
    CHECK(newest(0, 0x28, &e) && e.buttons == PAD_B);
    CHECK_EQ(st_call(hid, 125, &rq, &rs), R_HID(601));   // MergeSingleJoyAsDualJoy: Pro Controllers
    uint64_t hold[2] = {aruid, 0};
    rq = in(hold, 16);
    CHECK_EQ(st_call(hid, 120, &rq, &rs), 0);       // SetNpadJoyHoldType(Vertical)
    rq = in(&aruid, 8);
    CHECK_EQ(st_call(hid, 121, &rq, &rs), 0);
    CHECK_EQ(rs.out[0], 0);
    CHECK_EQ(sh32(0x3e208), 0);                     // and published
    rq = in(&aruid, 8);
    CHECK_EQ(st_call(hid, 203, &rq, &rs), 0);       // CreateActiveVibrationDeviceList
    CHECK_EQ(rs.nobjects, 1);
    IpcObject *list = rs.objects[0];
    uint32_t vh = 0x00000003u;
    rq = in(&vh, 4);
    CHECK_EQ(st_call(list, 0, &rq, &rs), 0);        // ActivateVibrationDevice
    vh = 0x00000903u;                               // npad id 9: none
    CHECK_EQ(st_call(list, 0, &rq, &rs), R_INVALID_ARGUMENT);
    ipc_object_unref(list);
    uint32_t touch[4] = {1920, 1080, 0x81, 0};
    rq = in(touch, 16);
    CHECK_EQ(st_call(hid, 1004, &rq, &rs), 0);
    rq = in(touch, 4);
    CHECK_EQ(st_call(hid, 1004, &rq, &rs), R_INVALID_SIZE);
    // DisconnectNpad(No1): the npad shows no style and its style event is signalled
    uint32_t id0[2] = {0, 0};
    rq = in(id0, 8);
    CHECK_EQ(st_call(hid, 106, &rq, &rs), 0);       // AcquireNpadStyleSetUpdateEventHandle
    CHECK_EQ(rs.ncopy, 1);
    uint32_t eh = rs.copy[0];
    signalled(c, eh);                               // clear what the connections left
    uint64_t disc[2] = {0, aruid};
    rq = in(disc, 16);
    CHECK_EQ(st_call(hid, 107, &rq, &rs), 0);       // DisconnectNpad(No1)
    CHECK_EQ(hid_npad_style(0), 0);
    CHECK(signalled(c, eh));
    st_svc(c, 0x16, 1, (uint64_t)eh);
    ipc_object_unref(hid);
    npad_device_remove(d), npad_device_remove(d2);
    npad_test_reset();
    IpcObject *fr = friend_u_new();
    rq = (IpcRequest){0};
    CHECK_EQ(st_call(fr, 0, &rq, &rs), 0);          // CreateFriendService
    CHECK_EQ(rs.nobjects, 1);
    ipc_object_unref(rs.objects[0]);
    ipc_object_unref(fr);
}

// ---- choosing the players' controllers (player1..player4, input.md#choosing-the-players) and the identities they name
static int on_npad(int i, const char *name) {   // npad i shows the controller called name
    const char *h = npad_test_holder(i);
    return hid_npad_style((uint32_t)i) != 0 && h && !strcmp(h, name);
}

static void t_choices(Cpu *c) {
    (void)c;
    // identities (pad_map_identity): the serial first, then a Windows device path, then a rank among identical ones
    char id[PAD_ID_MAX];
    CHECK(pad_map_identity(0x054c, 0x0ce6, "a0:ab:51:01:02:03", "\\\\?\\HID#VID_054C", 1, id, sizeof id));
    CHECK(!strcmp(id, "054c:0ce6:s=a0_ab_51_01_02_03"));
    CHECK(pad_map_identity(0x057e, 0x2009, "", "\\\\?\\HID#VID_057E&PID_2009#7&1a2b&0&0000#{4d1e55b2}", 1, id, sizeof id));
    CHECK(!strncmp(id, "057e:2009:p=", 12) && strlen(id) == 20);
    char again[PAD_ID_MAX];   // the same path, the same identity; another port, another
    pad_map_identity(0x057e, 0x2009, NULL, "\\\\?\\HID#VID_057E&PID_2009#7&1a2b&0&0000#{4d1e55b2}", 3, again, sizeof again);
    CHECK(!strcmp(id, again));
    pad_map_identity(0x057e, 0x2009, NULL, "\\\\?\\HID#VID_057E&PID_2009#7&1a2b&0&0001#{4d1e55b2}", 1, again, sizeof again);
    CHECK(strcmp(id, again) != 0);
    CHECK(pad_map_identity(0x045e, 0x028e, NULL, "XInput#0", 2, id, sizeof id) && !strcmp(id, "045e:028e:n=2"));
    CHECK(pad_map_identity(0x045e, 0x028e, NULL, "/dev/input/event7", 1, id, sizeof id) && !strcmp(id, "045e:028e:n=1"));
    CHECK(!pad_map_path_stable("XInput#0") && !pad_map_path_stable("/dev/hidraw3") && !pad_map_path_stable(NULL));
    static const char *const OK[] = {"auto", "none", "keyboard", "script2", "054c:0ce6:s=a0-ab-51-01-02-03",
                                     "057e:2009:p=0123abcd", "045e:028e:n=1", "054c:0ce6:s=x.2"};
    static const char *const BAD[] = {"", "Auto", "keybaord", "script", "script0", "054C:0ce6:s=1", "054c:0ce6:q=1",
                                      "054c:0ce6:s=", "054c-0ce6:s=1", "054c:0ce6:s=a b"};
    for (size_t k = 0; k < sizeof OK / sizeof *OK; k++) CHECK(pad_map_choice_valid(OK[k]));
    for (size_t k = 0; k < sizeof BAD / sizeof *BAD; k++) CHECK(!pad_map_choice_valid(BAD[k]));

    // the options as the composition root reads them: automatic by default, a typo automatic (said), duplicates refused
    InputChoice ch[INPUT_PLAYERS];
    char why[256] = "";
    const char *v1[INPUT_PLAYERS] = {"auto", "054c:0ce6:s=aa", "none", "keybaord"};
    CHECK(input_parse_players(v1, ch, why, sizeof why));
    CHECK(!ch[0].none && !ch[0].id[0] && !strcmp(ch[1].id, "054c:0ce6:s=aa") && ch[2].none && !ch[3].id[0]);
    const char *v2[INPUT_PLAYERS] = {"045e:028e:n=1", "auto", "045e:028e:n=1", "auto"};
    CHECK(!input_parse_players(v2, ch, why, sizeof why));
    CHECK(strstr(why, "player1 and player3") && strstr(why, "--list-controllers"));
    const char *v3[INPUT_PLAYERS] = {"keyboard", "keyboard", "auto", "auto"};
    CHECK(!input_parse_players(v3, ch, why, sizeof why));
    const char *v4[INPUT_PLAYERS] = {"none", "none", "auto", "auto"};   // none twice is no controller twice
    CHECK(input_parse_players(v4, ch, why, sizeof why));

    TestPad tp[5];
    PadDevice *d[5];
    static const char *const NAMES[5] = {"pad A", "pad B", "pad C", "pad X", "pad Z"};
    static const char *const IDS[5] = {"057e:2009:s=aa", "045e:028e:n=1", "045e:028e:n=2", "054c:0ce6:s=bb",
                                       "054c:0ce6:s=cc"};
    for (int k = 0; k < 5; k++) {
        d[k] = test_pad(NAMES[k], &tp[k]);
        snprintf(d[k]->id, sizeof d[k]->id, "%s", IDS[k]);
    }

    // automatic: the order of connection (the console's)
    npad_test_reset();
    app_setup();
    npad_choices_settle();
    npad_device_add(d[0], NPAD_JOIN_OWN), npad_device_add(d[1], NPAD_JOIN_OWN);
    CHECK(on_npad(0, "pad A") && on_npad(1, "pad B"));
    npad_device_remove(d[0]), npad_device_remove(d[1]);

    // fixed: player 1 is pad X; pad A, connecting first, leaves No1 to it; pad X takes No1 when it connects
    npad_test_reset();
    app_setup();
    npad_choose(1, NPAD_CHOICE_DEVICE, IDS[3]);
    npad_device_add(d[0], NPAD_JOIN_OWN);
    CHECK(on_npad(1, "pad A") && hid_npad_style(0) == 0);
    npad_device_add(d[3], NPAD_JOIN_OWN);
    npad_choices_settle();
    CHECK(on_npad(0, "pad X") && on_npad(1, "pad A"));
    CHECK_EQ(tp[3].player, 1);
    CHECK_EQ(tp[0].player, 2);
    // replug: pad X goes; pad B connecting meanwhile does not take No1; pad X comes back to No1
    npad_device_remove(d[3]);
    CHECK_EQ(hid_npad_style(0), 0);
    npad_device_add(d[1], NPAD_JOIN_OWN);
    CHECK(on_npad(2, "pad B") && hid_npad_style(0) == 0);
    npad_device_add(d[3], NPAD_JOIN_OWN);
    CHECK(on_npad(0, "pad X"));
    // turned off and on (a Bluetooth controller asleep): the same
    tp[3].s.connected = 0;
    npad_tick(0);
    CHECK_EQ(hid_npad_style(0), 0);
    tp[3].s.connected = 1;
    npad_tick(4 * MS);
    CHECK(on_npad(0, "pad X"));
    npad_device_remove(d[0]), npad_device_remove(d[1]), npad_device_remove(d[3]);

    // missing at the start: player 2 named pad Z, which is not connected; pad A and pad B wait on No1 and No3 until
    // the start's devices are found, then player 2 is automatic: pad B takes No2
    npad_test_reset();
    app_setup();
    npad_choose(2, NPAD_CHOICE_DEVICE, IDS[4]);
    npad_device_add(d[0], NPAD_JOIN_OWN), npad_device_add(d[1], NPAD_JOIN_OWN);
    CHECK(on_npad(0, "pad A") && on_npad(2, "pad B") && hid_npad_style(1) == 0);
    npad_choices_settle();
    CHECK(on_npad(0, "pad A") && on_npad(1, "pad B") && hid_npad_style(2) == 0);
    // pad Z connects later: its npad is held, so it takes the next free one; from then on No2 is kept for it
    npad_device_add(d[4], NPAD_JOIN_OWN);
    CHECK(on_npad(2, "pad Z"));
    npad_device_remove(d[1]);   // pad B leaves No2; pad C connecting does not take it (kept for pad Z)
    npad_device_add(d[2], NPAD_JOIN_OWN);
    CHECK(on_npad(3, "pad C") && hid_npad_style(1) == 0);
    npad_device_remove(d[4]), npad_device_add(d[4], NPAD_JOIN_OWN);   // pad Z replugged: its own No2
    CHECK(on_npad(1, "pad Z"));
    npad_device_remove(d[0]), npad_device_remove(d[2]), npad_device_remove(d[4]);

    // none: No2 is given to no controller; the keyboard named for player 3 sits there, not feeding player 1
    npad_test_reset();
    app_setup();
    npad_choose(2, NPAD_CHOICE_NONE, NULL);
    npad_choose(3, NPAD_CHOICE_DEVICE, "keyboard");
    TestPad kt;
    PadDevice *kb = test_pad("keys", &kt);
    snprintf(kb->id, sizeof kb->id, "keyboard");
    npad_device_add(kb, NPAD_JOIN_OWN);   // input_start adds the keyboard before the gamepads are found
    npad_choices_settle();
    npad_device_add(d[0], NPAD_JOIN_OWN), npad_device_add(d[1], NPAD_JOIN_OWN);
    CHECK(on_npad(2, "keys") && on_npad(0, "pad A") && on_npad(3, "pad B") && hid_npad_style(1) == 0);
    npad_device_remove(kb), npad_device_remove(d[0]), npad_device_remove(d[1]);

    // player1=none: a player-1 feeder feeds nobody
    npad_test_reset();
    app_setup();
    npad_choose(1, NPAD_CHOICE_NONE, NULL);
    npad_choices_settle();
    npad_device_add(kb, NPAD_JOIN_PLAYER1);
    CHECK_EQ(hid_npad_style(0), 0);
    npad_device_add(d[0], NPAD_JOIN_OWN);
    CHECK(on_npad(1, "pad A") && hid_npad_style(0) == 0);
    npad_device_remove(kb), npad_device_remove(d[0]);
    npad_test_reset();
    for (int k = 0; k < 5; k++) free(d[k]);
    free(kb);
}

// Player 1's look for the button icons (input.md#for-button-icons): the family of No1's controller as the table names
// it, the half and the sideways hold of a split pair, the face-buttons option, and one observer call per change.
static void count_call(void *ctx) { (*(int *)ctx)++; }
static const FamilyCase *family_case(const char *family) {
    for (size_t k = 0; k < sizeof FAMILY_CASES / sizeof *FAMILY_CASES; k++)
        if (!strcmp(FAMILY_CASES[k].family, family)) return &FAMILY_CASES[k];
    return NULL;
}
static int look_is(const char *family, int half, int sideways) {
    InputLook l;
    input_player1_look(&l);
    return (family ? l.family && !strcmp(l.family, family) : !l.family) && l.half == half && l.sideways == sideways;
}

static void t_look(Cpu *c) {
    (void)c;
    // the scripted controller's family is a row of the table; the keyboard's is a row of its own
    int script_row = 0, keyboard_row = 0;
    for (int k = 0; k < pad_map_families(); k++) {
        script_row |= !strcmp(pad_map_family_at(k)->family, PAD_FAMILY_SCRIPT);
        keyboard_row |= !strcmp(pad_map_family_at(k)->family, PAD_FAMILY_KEYBOARD);
    }
    CHECK(script_row && !keyboard_row);
    PadDevice *script = pad_script_new(NULL);
    CHECK(!strcmp(script->family, PAD_FAMILY_SCRIPT));

    npad_test_reset();
    app_setup();
    int calls = 0;
    CHECK(input_look_observe(count_call, &calls));
    CHECK(look_is(NULL, 0, 0));
    InputLook l;
    input_player1_look(&l);
    CHECK_EQ(l.face, INPUT_FACE_LABEL);   // the option's default
    cfg_set("face-buttons", "position", "self-test");
    input_player1_look(&l);
    CHECK_EQ(l.face, INPUT_FACE_POSITION);
    cfg_set("face-buttons", "label", "self-test");
    // the keyboard alone is player 1's controller
    PadDevice *kbd = pad_keyboard_new("default");
    npad_device_add(kbd, NPAD_JOIN_PLAYER1);
    npad_tick(0);
    npad_choices_settle();
    CHECK_EQ(calls, 1);
    CHECK(look_is(PAD_FAMILY_KEYBOARD, 0, 0));
    input_player1_look(&l);
    CHECK_EQ(l.generation, 1);
    // a DualSense connects: it is player 1 (the keyboard feeds it); one call, none in a round without a change
    const FamilyCase *ds = family_case("DualSense"), *pair = family_case("Joy-Con pair");
    CHECK(ds && pair);
    Synth sy = {.r = {.connected = 1}}, sp = {.r = {.connected = 1}};
    GpSource src = {.ctx = &sy, .read = sy_read, .rumble = sy_rumble, .lights = sy_lights};
    PadDevice *d = pad_gamepad_new(&ds->d, &src, GP_FACE_LABEL);
    npad_device_add(d, NPAD_JOIN_OWN);
    npad_tick(4 * MS);
    CHECK_EQ(calls, 2);
    CHECK(look_is("DualSense", 0, 0));
    npad_tick(8 * MS);
    CHECK_EQ(calls, 2);
    // the look follows the hands: a key shows the keyboard while the DualSense stays No1's controller, held keys and a
    // round without a new press change nothing, the pad's next press shows the pad
    plat_key_set(PLAT_KEY_ENTER, 1);
    npad_tick(9 * MS);
    CHECK_EQ(calls, 3);
    CHECK(look_is(PAD_FAMILY_KEYBOARD, 0, 0) && player1() == d);
    sy.r.raw.buttons = 1u << GP_SOUTH;
    npad_tick(10 * MS);   // both held: the last one pressed
    npad_tick(10 * MS + MS / 2);
    CHECK_EQ(calls, 4);
    CHECK(look_is("DualSense", 0, 0));
    plat_keys_release();
    sy.r.raw.buttons = 0;
    npad_tick(11 * MS);
    CHECK_EQ(calls, 4);
    // it goes: no controller on No1 (the game asks for one), then a key makes the keyboard player 1 again
    npad_device_remove(d);
    npad_tick(12 * MS);
    CHECK_EQ(calls, 5);
    CHECK(look_is(NULL, 0, 0));
    plat_key_set(PLAT_KEY_ENTER, 1);
    npad_tick(14 * MS);
    plat_keys_release();
    CHECK_EQ(calls, 6);
    CHECK(look_is(PAD_FAMILY_KEYBOARD, 0, 0));
    // a Joy-Con pair: player 1; the game splits it (its left Joy-Con, sideways), then merges it again
    GpSource ps = {.ctx = &sp, .read = sy_read, .rumble = sy_rumble, .lights = sy_lights};
    PadDevice *jp = pad_gamepad_new(&pair->d, &ps, GP_FACE_LABEL);
    npad_device_add(jp, NPAD_JOIN_OWN);
    npad_tick(16 * MS);
    CHECK(look_is("Joy-Con pair", 0, 0));
    uint32_t to = 0;
    CHECK_EQ(hid_npad_joy_single(0, 0, &to), 1);
    npad_tick(20 * MS);
    CHECK(look_is("Joy-Con pair", 1, 1));
    CHECK_EQ(hid_npad_merge(0, to), 0);
    npad_tick(24 * MS);
    CHECK(look_is("Joy-Con pair", 0, 0));
    CHECK_EQ(calls, 9);
    npad_device_remove(jp), npad_device_remove(kbd);
    npad_tick(28 * MS);
    CHECK(look_is(NULL, 0, 0));
    CHECK_EQ(calls, 10);
    npad_test_reset();
    pad_gamepad_free(d), pad_gamepad_free(jp);
    free(kbd->state), free(kbd);
    free(script->state), free(script);
}

// doc: docs/dev/reference/input.md#the-keyboard, docs/dev/reference/input.md#gamepads
static void t_short_presses(Cpu *c) {
    (void)c;
    uint8_t keys[PLAT_KEY_COUNT];
    KeyMap map;
    char why[128];
    PadState pad;
    CHECK(pad_map_keyboard("A=Q,B=Q", &map, why, sizeof why));
    plat_keys_release();
    plat_key_set(PLAT_KEY_Q, 1);
    plat_key_set(PLAT_KEY_Q, 0);
    CHECK(!plat_key_down(PLAT_KEY_Q));
    plat_keys_sample(keys);
    pad_map_keys_sample(&map, keys, &pad);
    CHECK_EQ(pad.buttons & (PAD_A | PAD_B), PAD_A | PAD_B);
    plat_keys_sample(keys);
    CHECK(!keys[PLAT_KEY_Q]);
    plat_key_set(PLAT_KEY_Q, 1);
    plat_keys_sample(keys);
    CHECK(keys[PLAT_KEY_Q]);
    plat_key_set(PLAT_KEY_Q, 1);   // a repeat, followed by a release
    plat_key_set(PLAT_KEY_Q, 0);
    plat_keys_sample(keys);
    CHECK(!keys[PLAT_KEY_Q]);
    plat_key_set(PLAT_KEY_Q, 1);
    plat_keys_release();
    plat_keys_sample(keys);
    CHECK(!keys[PLAT_KEY_Q]);

    GpSamples samples = {0};
    GpReading down = {.connected = 1, .raw = {.buttons = 1u << GP_EAST, .lx = 26000,
                      .lt = GP_TRIGGER_PRESS + 1, .rt = GP_TRIGGER_PRESS}, .motion_valid = 1};
    GpReading up = {.connected = 1, .battery_percent = 42}, r;
    gp_samples_publish(&samples, &down, 1);
    gp_samples_publish(&samples, &up, 1);
    gp_samples_read(&samples, &r, 1);
    CHECK_EQ(r.raw.buttons, down.raw.buttons);
    CHECK_EQ(r.raw.lt, GP_TRIGGER_PRESS + 1);
    CHECK_EQ(r.raw.rt, 0);
    CHECK(!r.motion_valid && !r.raw.lx && r.battery_percent == 42);
    gp_samples_read(&samples, &r, 1);
    CHECK(!r.raw.buttons && !r.raw.lt);
    gp_samples_publish(&samples, &down, 1);
    gp_samples_read(&samples, &r, 1);
    CHECK(r.raw.buttons && r.raw.lx && r.motion_valid);
    gp_samples_publish(&samples, &down, 1);
    gp_samples_publish(&samples, &up, 1);
    gp_samples_read(&samples, &r, 1);
    CHECK(!r.raw.buttons && !r.raw.lt);
    gp_samples_publish(&samples, &down, 1);
    gp_samples_read(&samples, &r, 0);   // focus lost before the next poll
    CHECK(r.connected && !r.raw.buttons && !r.raw.lx && !r.motion_valid && !r.raw.lt);
    gp_samples_read(&samples, &r, 1);
    CHECK(!r.raw.buttons && !r.raw.lt);
    gp_samples_publish(&samples, &down, 1);
    gp_samples_publish(&samples, &(GpReading){0}, 1);
    gp_samples_publish(&samples, &up, 1);
    gp_samples_read(&samples, &r, 1);
    CHECK(r.connected && !r.raw.buttons && !r.raw.lt);
    gp_samples_publish(&samples, &down, 1);
    gp_samples_read(&samples, &r, 2);   // lost and regained focus between samples
    CHECK(r.connected && !r.raw.buttons && !r.raw.lt && !r.raw.lx && !r.motion_valid);
    gp_samples_publish(&samples, &down, 2);
    gp_samples_publish(&samples, &up, 3);   // same transition between SDL polls
    gp_samples_read(&samples, &r, 3);
    CHECK(!r.raw.buttons && !r.raw.lt && r.battery_percent == 42);
    gp_samples_publish(&samples, &down, 3);
    gp_samples_read(&samples, &r, 3);
    CHECK(r.raw.buttons && r.raw.lt && r.motion_valid);
}

typedef struct {
    InputSample last;
    int calls;
} FilterLog;

static int record_filter(void *ctx, const InputSample *s) {
    FilterLog *log = ctx;
    log->last = *s;
    log->calls++;
    return 1;
}

// doc: docs/dev/reference/input.md#the-menus-hold
static void t_filter_disconnect(Cpu *c) {
    (void)c;
    npad_test_reset();
    FilterLog menu = {0}, next = {0};
    input_filter_set(record_filter, &menu);
    TestPad tp;
    PadDevice *d = test_pad("menu pad", &tp);
    tp.s.buttons = PAD_PLUS | PAD_MINUS;
    tp.s.ly = 24000;
    npad_device_add(d, NPAD_JOIN_OWN);
    npad_tick(MS);
    CHECK(menu.last.connected && menu.last.buttons == tp.s.buttons && menu.last.ly == tp.s.ly);
    int slot = menu.last.slot;
    npad_device_remove(d);   // removed by a scan between two HID rounds
    CHECK_EQ(menu.calls, 2);
    CHECK(menu.last.slot == slot && !menu.last.connected && !menu.last.buttons && !menu.last.ly);
    input_filter_set(record_filter, &next);
    npad_device_add(d, NPAD_JOIN_OWN);
    npad_tick(2 * MS);
    CHECK(next.last.slot == slot && next.last.connected && next.last.buttons == tp.s.buttons);
    tp.s.connected = 0;   // reported by a device while its last values still say held
    npad_tick(3 * MS);
    CHECK(!next.last.connected && !next.last.buttons && !next.last.ly);
    npad_tick(4 * MS);
    npad_device_remove(d);
    CHECK_EQ(next.calls, 2);
    CHECK_EQ(menu.calls, 2);
    input_filter_set(NULL, NULL);
    tp.s.connected = 1;
    npad_device_add(d, NPAD_JOIN_OWN);
    npad_tick(5 * MS);
    npad_device_remove(d);
    CHECK_EQ(next.calls, 2);

    // A split can use a lower slot freed by a different device. Only the first entry is sampled.
    npad_test_reset();
    TestPad pair_pad;
    PadDevice *pair = kind_pad("menu pair", &pair_pad, PAD_KIND_JOY_PAIR);
    npad_device_add(d, NPAD_JOIN_OWN);
    npad_device_add(pair, NPAD_JOIN_OWN);
    npad_device_remove(d);
    app_setup();
    input_filter_set(record_filter, &next);
    pair_pad.s.buttons = PAD_UP;
    npad_tick(6 * MS);
    CHECK(next.last.connected && next.last.slot == 1 && next.last.buttons == PAD_UP);
    uint32_t to = 0;
    CHECK_EQ(hid_npad_joy_single(0, 0, &to), 1);
    CHECK(!next.last.connected && next.last.slot == 1 && !next.last.buttons);
    npad_tick(7 * MS);
    CHECK(next.last.connected && next.last.slot == 0);
    CHECK_EQ(hid_npad_merge(0, to), 0);
    CHECK(!next.last.connected && next.last.slot == 0);
    input_filter_set(NULL, NULL);
    npad_device_remove(pair);
    free(pair);
    free(d);
    npad_test_reset();
}

// doc: docs/dev/reference/input.md#session-order
// ---- the player's own layout: swaps only, its text, and a gamepad through npad: the menu reads the usual buttons
static uint64_t npad1_buttons(void) {
    Common e;
    newest(0, 0x28, &e);
    return e.buttons;
}
static void t_layout(Cpu *c) {
    (void)c;
    enum { A = 0, B = 1, X = 2, ZL = 8 };
    PadLayout l = pad_layout_bind(PAD_LAYOUT_USUAL, A, B);
    CHECK(pad_layout_source(l, A) == B && pad_layout_source(l, B) == A && pad_layout_source(l, X) == X);
    CHECK_EQ(pad_layout_apply(l, PAD_A | PAD_ZL | PAD_LEFT_SL), PAD_B | PAD_ZL | PAD_LEFT_SL);
    l = pad_layout_bind(l, A, ZL);   // A on ZL; ZL takes the button A had, B's
    CHECK_EQ(pad_layout_apply(l, PAD_ZL), PAD_A);
    CHECK_EQ(pad_layout_apply(l, PAD_B), PAD_ZL);
    CHECK_EQ(pad_layout_apply(l, PAD_A), PAD_B);
    CHECK_EQ(pad_layout_bind(l, A, ZL), l);
    CHECK_EQ(pad_layout_apply(l, 0xffff), 0xffff);   // every button still presses one
    char text[256], why[256];
    PadLayout back = 0;
    pad_layout_text(l, text, sizeof text);
    CHECK(!strcmp(text, "A=ZL,B=A,ZL=B"));
    CHECK(pad_layout_parse(text, &back, why, sizeof why) && back == l);
    pad_layout_text(PAD_LAYOUT_USUAL, text, sizeof text);
    CHECK(!strcmp(text, "default"));
    CHECK(pad_layout_parse("default", &back, why, sizeof why) && back == PAD_LAYOUT_USUAL);
    static const char *const BAD[] = {"A=B", "A=NOPE,B=A", "LS_UP=A", "A", "A=B,B=A,X=Y"};
    for (int k = 0; k < (int)(sizeof BAD / sizeof *BAD); k++) {
        why[0] = 0;
        CHECK(!pad_layout_parse(BAD[k], &back, why, sizeof why) && back == PAD_LAYOUT_USUAL && why[0]);
    }

    npad_test_reset();
    app_setup();
    const FamilyCase *pro = family_case("Switch Pro Controller");
    Synth sy = {.r = {.connected = 1, .raw = {.buttons = 1u << GP_EAST}}};
    PadDevice *d = pad_gamepad_new(&pro->d, &(GpSource){.ctx = &sy, .read = sy_read}, GP_FACE_POSITION);
    npad_device_add(d, NPAD_JOIN_OWN);
    npad_tick(0);
    CHECK_EQ(npad1_buttons() & 0xffff, PAD_A);
    pad_layout_set(pad_layout_bind(PAD_LAYOUT_USUAL, A, B));
    npad_tick(4 * MS);
    CHECK_EQ(npad1_buttons() & 0xffff, PAD_B);
    FilterLog seen = {0};
    input_filter_set(record_filter, &seen);
    npad_tick(8 * MS);
    CHECK_EQ(seen.last.buttons & 0xffff, PAD_A);   // what the menu gets
    input_filter_set(NULL, NULL);
    pad_layout_set(PAD_LAYOUT_USUAL);
    npad_test_reset();
    pad_gamepad_free(d);
}

static void t_order(Cpu *c) {
    (void)c;
    npad_test_reset();
    app_setup();
    TestPad state[5];
    PadDevice *pads[5];
    InputSeats seats;
    for (int i = 0; i < 5; i++) {
        pads[i] = test_pad("Same Model", &state[i]);
        snprintf(pads[i]->id, sizeof pads[i]->id, "script%d", i + 1);
        if (i < 4) npad_device_add(pads[i], NPAD_JOIN_OWN);
    }
    state[3].s.buttons = PAD_A;
    npad_tick(0);
    input_seats(&seats);
    for (int i = 0; i < 4; i++) {
        CHECK(seats.seat[i].occupied && seats.seat[i].movable);
        CHECK_EQ(seats.seat[i].pressed, i == 3);
    }
    CHECK(!input_move(4, 0, seats.generation) && !input_move(1, -1, seats.generation));
    CHECK(!input_move(0, 0, seats.generation));
    npad_applet_hold(1);
    CHECK(!input_move(0, 3, seats.generation));
    npad_applet_hold(0);
    CHECK(input_move(3, 0, seats.generation));
    CHECK(!input_move(0, 1, seats.generation));
    CHECK_EQ(state[0].player, 4);
    CHECK_EQ(state[3].player, 1);
    CHECK_EQ(state[3].vibrations, 2);
    CHECK_EQ(state[0].vibrations, 2);
    CHECK(player1() == pads[3]);
    npad_tick(4 * MS);
    Common e;
    CHECK(newest(0, 0x28, &e) && e.buttons == PAD_A);
    CHECK(newest(3, 0x28, &e) && !e.buttons);
    input_seats(&seats);
    npad_device_remove(pads[3]);
    CHECK(!input_move(1, 2, seats.generation));
    npad_device_add(pads[4], NPAD_JOIN_OWN);
    input_seats(&seats);
    CHECK(!seats.seat[0].occupied && !seats.seat[0].movable && !state[4].player);
    npad_device_add(pads[3], NPAD_JOIN_OWN);
    CHECK_EQ(state[3].player, 1);
    CHECK_EQ(state[1].player, 2);
    CHECK_EQ(state[2].player, 3);
    npad_device_remove(pads[4]);
    npad_device_remove(pads[1]);
    input_seats(&seats);
    CHECK(input_move(2, 1, seats.generation));
    CHECK_EQ(state[2].player, 2);
    npad_device_add(pads[1], NPAD_JOIN_OWN);
    CHECK_EQ(state[1].player, 3);
    for (int i = 0; i < 5; i++) npad_device_remove(pads[i]), free(pads[i]);
    npad_test_reset();
}

// input-on-read: rounds made for the game's reads between the 4 ms ones. Times in ms from 1000.
static uint64_t sampling_of(int i) {
    Common e;
    return newest(i, 0x28, &e) ? e.sampling : 0;
}
static uint64_t buttons_of(int i) {
    Common e;
    return newest(i, 0x28, &e) ? e.buttons : UINT64_MAX;
}
static void t_on_read(Cpu *c) {
    (void)c;
    int was = npad_on_read;
    npad_test_reset();
    npad_on_read = 1;
    TestPad a, b;
    PadDevice *d[2] = {test_pad("pad 1", &a), test_pad("pad 2", &b)};
    npad_device_add(d[0], NPAD_JOIN_OWN), npad_device_add(d[1], NPAD_JOIN_OWN);
    app_setup();
    const uint64_t T = 1000 * MS;
    // a game that never reads: a tap lives one round, as without the option
    a.s.buttons = PAD_A;
    npad_tick(T);
    a.s.buttons = 0;
    npad_tick(T + 4 * MS);
    CHECK_EQ(buttons_of(0), 0);
    // the read sees what the device has now, in the next sample; a read just after shares it
    uint64_t n = sampling_of(0);
    a.s.buttons = PAD_B;
    CHECK_EQ(npad_read_at(T + 5 * MS, 0), 1);
    CHECK_EQ(buttons_of(0), PAD_B);
    CHECK_EQ(sampling_of(0), n + 1);
    CHECK_EQ(npad_read_at(T + 5 * MS + MS / 4, 1), 0);
    CHECK_EQ(sampling_of(0), n + 1);
    CHECK_EQ(sampling_of(1), n + 1);
    a.s.buttons = 0;
    npad_tick(T + 8 * MS);
    CHECK_EQ(sampling_of(0), n + 2);
    CHECK_EQ(npad_read_at(T + 21 * MS, 0), 1);
    CHECK_EQ(npad_read_at(T + 21 * MS, 1), 0);
    CHECK_EQ(buttons_of(0), 0);
    // taps of both players between two reads: rounds pass, each is there for its own player's read, once
    a.s.buttons = PAD_A, b.s.buttons = PAD_X;
    npad_tick(T + 24 * MS);
    a.s.buttons = b.s.buttons = 0;
    npad_tick(T + 28 * MS), npad_tick(T + 32 * MS);
    CHECK_EQ(npad_read_at(T + 37 * MS, 0), 1);
    CHECK_EQ(buttons_of(0), PAD_A);
    npad_tick(T + 37 * MS + MS / 8);             // a round before the lifted reader loads the sample
    CHECK_EQ(buttons_of(0), PAD_A);
    CHECK_EQ(npad_read_at(T + 38 * MS, 0), 1);   // the same step reads again
    CHECK_EQ(buttons_of(0), PAD_A);
    CHECK_EQ(npad_read_at(T + 38 * MS, 1), 0);
    CHECK_EQ(buttons_of(1), PAD_X);
    CHECK_EQ(npad_read_at(T + 54 * MS, 0), 1);   // the next step
    CHECK_EQ(buttons_of(0), 0);
    CHECK_EQ(npad_read_at(T + 54 * MS + MS / 8, 1), 1);   // sharing would show player 2's tap a second time
    CHECK_EQ(buttons_of(1), 0);
    // a clock read before another thread's round does not take time back
    npad_tick(T + 60 * MS);
    n = sampling_of(0);
    CHECK_EQ(npad_read_at(T + 59 * MS, 0), 1);
    CHECK_EQ(sampling_of(0), n + 1);
    // held by an applet: nothing is kept for later, and a read makes no round
    a.s.buttons = PAD_A;
    npad_applet_hold(1);
    npad_tick(T + 64 * MS);
    CHECK_EQ(npad_read_at(T + 65 * MS, 0), 0);
    a.s.buttons = 0;
    npad_tick(T + 68 * MS);
    npad_applet_hold(0);
    CHECK_EQ(npad_read_at(T + 70 * MS, 0), 1);
    CHECK_EQ(buttons_of(0), 0);
    // the motion samples stay with the sampling rounds: one every 5 ms, whatever the reads
    a.s.motion_valid = 1, a.s.motion[0] = (PadMotion){{0, 0, -1}, {0, 0, 0}};
    hid_npad_six_axis(0x00000003u, 1);
    SixAxisState s;
    npad_tick(T + 100 * MS);
    CHECK(newest_six(0, 0x1758, &s));
    int64_t first = s.sampling;
    for (uint64_t k = 1; k <= 20; k++) {
        CHECK_EQ(npad_read_at(T + (100 + 5 * k) * MS - 2 * MS, 0), 1);
        npad_tick(T + (100 + 5 * k) * MS);
    }
    CHECK(newest_six(0, 0x1758, &s) && s.sampling == first + 20 && s.delta_ns == 5 * (int64_t)MS);
    npad_device_remove(d[0]), npad_device_remove(d[1]);
    npad_test_reset();
    npad_on_read = was;
    free(d[0]), free(d[1]);
}

// The bounded wait for the gamepads' thread, and which slow calls the log says.
static GpAsk g_ask;
static int g_wakes;
static void ask_answer(void) { g_wakes++, gp_answer(&g_ask, g_ask.want, plat_now_ns()); }
static void ask_ignore(void) { g_wakes++; }
static void t_ask(Cpu *c) {
    (void)c;
    g_ask = (GpAsk){0}, g_wakes = 0;
    CHECK(gp_ask(&g_ask, ask_answer) && g_wakes == 1 && !gp_ask_waits(&g_ask));
    g_ask.at_ns = plat_now_ns() + 1000 * MS;   // a reading that stays young
    CHECK(gp_ask(&g_ask, ask_answer) && g_wakes == 1);
    // no answer: one wait of the bound, then none until the thread answers
    g_ask.at_ns = 0;
    uint64_t t0 = plat_now_ns();
    CHECK(!gp_ask(&g_ask, ask_ignore));
    CHECK(plat_now_ns() - t0 >= GP_ASK_WAIT_NS);
    CHECK(gp_ask_waits(&g_ask) && g_ask.late_ns);
    uint64_t late = g_ask.late_ns;
    CHECK(!gp_ask(&g_ask, ask_ignore) && g_ask.late_ns == late && g_wakes == 3);
    CHECK(gp_answer(&g_ask, g_ask.want, plat_now_ns()) >= GP_ASK_WAIT_NS);
    CHECK(!g_ask.late_ns && !gp_ask_waits(&g_ask));
    CHECK_EQ(gp_answer(&g_ask, g_ask.want, plat_now_ns()), 0);

    static GpSlow slow;
    static const char *const NAMES[2] = {"one", "two"};
    uint32_t unsaid = 9;
    slow = (GpSlow){0};
    CHECK(!gp_slow(&slow, NAMES[0], GP_SLOW_NS - 1, 5000 * MS, &unsaid));
    CHECK(gp_slow(&slow, NAMES[0], GP_SLOW_NS, 5000 * MS, &unsaid) && unsaid == 0);
    CHECK(!gp_slow(&slow, NAMES[0], GP_SLOW_NS, 5001 * MS, &unsaid));
    CHECK(!gp_slow(&slow, NAMES[0], GP_SLOW_NS, 5999 * MS, &unsaid));
    CHECK(gp_slow(&slow, NAMES[1], GP_SLOW_NS, 5999 * MS, &unsaid) && unsaid == 0);
    CHECK(gp_slow(&slow, NAMES[0], GP_SLOW_NS, 6000 * MS, &unsaid) && unsaid == 2);
    char many[60][4];
    for (int i = 0; i < 60; i++) {   // more names than rows: the last row is everyone else's
        snprintf(many[i], sizeof many[i], "n%d", i);
        gp_slow(&slow, many[i], GP_SLOW_NS, 7000 * MS, &unsaid);
    }
    CHECK(gp_slow(&slow, NAMES[0], GP_SLOW_NS, 7500 * MS, &unsaid) && unsaid == 0);
}

const SelfTest st_input[] = {
    {"input-session-order", NULL, t_order},
    {"input-filter-disconnect", NULL, t_filter_disconnect},
    {"input-short-presses", NULL, t_short_presses},
    {"input-pad-script", NULL, t_pad_script},
    {"input-maps", NULL, t_maps},
    {"input-layout", NULL, t_layout},
    {"input-hid-shmem", NULL, t_hid_shmem},
    {"input-players", NULL, t_players},
    {"input-six-axis", NULL, t_six_axis},
    {"input-joycons", NULL, t_joycons},
    {"input-stand-in", NULL, t_stand_in},
    {"input-families", NULL, t_families},
    {"input-rumble", NULL, t_rumble},
    {"input-hd-routing", NULL, t_hd_routing},
    {"input-hd-volume", NULL, t_hd_volume},
    {"input-hd-page", NULL, t_hd_page},
    {"input-hid-service", NULL, t_hid_service},
    {"input-choices", NULL, t_choices},
    {"input-look", NULL, t_look},
    {"input-on-read", NULL, t_on_read},
    {"input-ask", NULL, t_ask},
    {NULL, NULL, NULL},
};
