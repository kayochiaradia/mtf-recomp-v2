// Switch 2 controllers over Bluetooth LE: the protocol on reports recorded from real Joy-Con 2s, and whole
// conversations with controllers of the test's own, up to the game's npads.
// doc: docs/dev/reference/switch2-bluetooth.md
//
// The recorded bytes and their values are mkw-recomp's tests/runtime/input/test_switch2_proto.c @ d44ba714 (MIT), from
// seedds/mkw-neo (MIT, Copyright (c) seedds): THIRD_PARTY_NOTICES.md.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "input/hid_shmem.h"
#include "input/npad.h"
#include "input/pad_switch2.h"
#include "input/switch2_proto.h"
#include "platform/platform.h"
#include "selftest.h"

static int unhex(const char *h, uint8_t *out) {
    int n = 0;
    for (unsigned v; h[0] && sscanf(h, "%2x", &v) == 1; h += 2) out[n++] = (uint8_t)v;
    return n;
}
static int near_to(float a, float b, float by) { return fabsf(a - b) <= by; }

static const char DOWN_L[] = "48520000000001e0ff0f13e882fff77f000000000000000000b1ff5bfef1fda70d00110800000000000116a9b3"
                             "00fdff8d005d0aef0bf0ffefffe7ff000000";
static const char A_R[] = "722e0000080000e0ff0ffff77ff2a77d000000000000000000a000160002ff880d002608000000000001af628a00"
                          "fdff000000000000000000000000000000";
static const uint8_t PC[6] = {0x2f, 0x20, 0xb1, 0xf3, 0x89, 0xc8};

static void t_reports(Cpu *c) {
    (void)c;
    uint8_t b[128];
    S2Report r;
    int n = unhex(DOWN_L, b);
    CHECK_EQ(n, 63);
    CHECK(s2_report(b, 63, &r) && r.clock_ms == 0x5248 && r.battery_mv > 3000 && r.battery_mv < 4400);
    CHECK_EQ(r.accel[1], 0x0a5d);
    CHECK_EQ(r.gyro[2], -25);
    GpRaw raw = {0};
    s2_buttons(r.buttons, &raw);
    CHECK_EQ(raw.buttons, 1u << GP_DPAD_DOWN);
    CHECK(!s2_report(b, 0x3b, &r) && !s2_report(b, 0x60, &r));
    unhex(A_R, b);
    CHECK(s2_report(b, 63, &r) && r.rx == 2034 && r.ry == 2010);
    raw = (GpRaw){0};
    s2_buttons(r.buttons | S2_ZR | S2_SR_R, &raw);
    CHECK(raw.buttons == (1u << GP_EAST | 1u << GP_RIGHT_PADDLE1) && raw.rt > GP_TRIGGER_PRESS && raw.lt == 0);
    CHECK(s2_battery_percent(4000) == 100 && s2_battery_percent(3200) == 50 && s2_battery_percent(3000) == 15);
    CHECK_EQ(s2_battery_percent(0), -1);
}

static void t_commands(Cpu *c) {
    (void)c;
    uint8_t b[128], f[S2_FRAME + S2_PAYLOAD_MAX], p[8];
    uint16_t product;
    static const uint8_t OTHER[6] = {1, 2, 3, 4, 5, 6};
    size_t n = (size_t)unhex("0100037e0566200001002f20b1f389c80f00000000000000", b);   // paired with this PC
    CHECK(s2_advert(b, n, PC, &product) == S2_WAKE && product == S2_JOYCON_R);
    CHECK_EQ(s2_advert(b, n, OTHER, &product), S2_IGNORE);                               // another host's
    unhex("0100037e0567200001000000000000000f00000000000000", b);                        // Sync held
    CHECK(s2_advert(b, n, PC, &product) == S2_PAIR && product == S2_JOYCON_L);
    CHECK_EQ(s2_advert(b, 15, PC, &product), S2_IGNORE);
    b[3] = 0x7f;
    CHECK_EQ(s2_advert(b, n, PC, &product), S2_IGNORE);
    s2_memory_payload(p, 0x40, S2_AT_IDENTITY);
    CHECK_EQ(s2_command(f, S2_CMD_MEMORY, S2_MEMORY_READ, p, 8), 16);
    unhex("0291010400080000" "407e000000300100", b);
    CHECK(!memcmp(f, b, 16));
    CHECK_EQ(s2_command(f, 1, 1, f, S2_PAYLOAD_MAX + 1), 0);
    n = (size_t)unhex("150101031078000001", b);
    CHECK(s2_reply_to(b, n, S2_CMD_PAIR) && !s2_reply_to(b, n, S2_CMD_LIGHTS) && !s2_reply_to(b, 7, S2_CMD_PAIR));
    char serial[15];
    n = (size_t)unhex("0100484357353130303432333437323400007e0566200108023232", b);
    CHECK(s2_identity(b, n, &product, serial) && product == S2_JOYCON_R && !strcmp(serial, "HCW51004234724"));
    CHECK(!s2_identity(b, 10, &product, serial));
}

static void t_calibration(Cpu *c) {
    (void)c;
    uint8_t b[32];
    S2Stick s;
    int32_t x, y;
    s2_stick_default(&s);
    unhex("ffffffffffffffffffffff", b);
    CHECK(!s2_stick_parse(b, 11, &s) && !s2_stick_parse_user(b, 11, &s) && s.cx == 2048);
    int n = unhex("2ff87c97944c9d9446ffff", b);   // a right Joy-Con 2's
    CHECK(!s2_stick_parse_user(b, (size_t)n, &s));   // without the mark
    CHECK(s2_stick_parse(b, (size_t)n, &s) && s.cx == 2095 && s.cy == 1999 && s.up_x == 1175 && s.up_y == 1225);
    CHECK(s.down_x == 1181 && s.down_y == 1129);
    s2_stick_apply(&s, 3270, 1999, &x, &y);
    CHECK(x == 32767 && y == 0);
    s2_stick_apply(&s, 2095 + 20, 1999 - 20, &x, &y);
    CHECK(x == 0 && y == 0);
    s2_stick_apply(&s, 2095 - 1181, 1999 + 2000, &x, &y);
    CHECK(x == -32767 && y == 32767);
    float off[3] = {0};
    unhex("8882d24154afec3a4d5abbbce3ccfcbb", b);
    CHECK(s2_gyro_factory(b, 16, off) && near_to(off[0], 1.48f, 0.05f) && near_to(off[1], -18.72f, 0.05f));
    memset(b + 4, 0xff, 4);
    CHECK(!s2_gyro_factory(b, 16, off) && !s2_gyro_factory(b, 15, off));   // not a number; cut
}

// Upright, face up and still, gravity reads +1 G on the controller's z: the console's (0, 0, -1); its turns are the
// console's as they are.
static void t_motion(Cpu *c) {
    (void)c;
    const S2Report r = {.accel = {100, 200, 4096}, .gyro = {1000, 2000, 3000}};
    float a[3], g[3];
    PadMotion m;
    s2_motion(&r, NULL, a, g);
    pad_map_motion(a, g, &m);
    CHECK(near_to(m.accel[0], -100.f / 4096, 1e-5f) && near_to(m.accel[1], -200.f / 4096, 1e-5f) && near_to(m.accel[2], -1, 1e-5f));
    const float TURNS = 0.0607f / 360;
    for (int i = 0; i < 3; i++) CHECK(near_to(m.gyro[i], (float)r.gyro[i] * TURNS, 1e-4f));
    S2Rest rest = {0};
    S2Report q = {.accel = {0, 0, 4096}, .gyro = {18, -20, -4}};
    for (int i = 0; i < 33; i++) s2_rest(&rest, &q);
    CHECK(rest.have && rest.bias[0] == 18 && rest.bias[1] == -20);
    for (int i = 0; i < 100; i++) q.gyro[0] = i & 1 ? 500 : -500, s2_rest(&rest, &q);   // shaken: nothing learnt
    CHECK(rest.bias[0] == 18);
    s2_motion(&q, rest.bias, a, g);
    CHECK(near_to(g[2], 0, 1e-6f));
    S2Rest slow = {0};
    q.gyro[0] = 200;                                       // 12 degrees a second is a turn, not rest
    for (int i = 0; i < 40; i++) s2_rest(&slow, &q);
    CHECK(!slow.have);
}

static void t_vibration(Cpu *c) {
    (void)c;
    S2Haptic h = s2_haptic(&(PadVibration){0.5f, 160, 0.25f, 320});
    CHECK(h.low_hz == 385 && h.high_hz == 481 && h.low_amp == 501 && h.high_amp == 251);   // x 0.98 x 1023
    h = s2_haptic(&(PadVibration){1, 110, 1, 1e6f});                                        // 0.98 together
    CHECK(h.low_hz == 333 && h.high_hz == 1023 && h.low_amp == 501 && h.high_amp == 501);
    h = s2_haptic(&(PadVibration){NAN, NAN, -1, 0});
    CHECK(h.low_hz == 0 && h.low_amp == 0 && h.high_hz == 0 && h.high_amp == 0);
    const S2Haptic a[3] = {{385, 1023, 481, 1023}, {1, 0, 0, 0}}, b[3] = {{0}};
    uint8_t p[S2_VIBRATE_PACKET];
    s2_vibrate_packet(p, a, b, 2);
    uint64_t v = 0;
    memcpy(&v, p + 2, 5);
    CHECK(v == (385ull | 1023ull << 10 | 481ull << 20 | 1023ull << 30) && p[0] == 0 && p[1] == 0x72 && p[7] == 1 && p[17] == 0x72);

    // each value plays once, in the first 5 ms slot that ends after it
    const uint64_t ms = 1000000;
    static S2VibrateLog log;
    memset(&log, 0, sizeof log);
    S2VibrateCursor cur = {0};
    const S2Haptic on = {385, 600, 481, 0}, off = {385, 0, 481, 0};
    S2Haptic out[3][2];
    s2_log_add(&log, 101 * ms, 0, on), s2_log_add(&log, 106 * ms, 0, off);
    s2_log_play(&log, &cur, 1, 120 * ms, out);
    CHECK(out[0][0].low_amp == 600 && out[1][0].low_amp == 0 && out[2][0].low_amp == 0 && cur.end == 115 * ms);
    s2_log_add(&log, 116 * ms, 1, on);                                  // the other side: no slot for this one
    s2_log_add(&log, 121 * ms, 0, on), s2_log_add(&log, 122 * ms, 0, off);   // two in a slot: the second waits
    s2_log_play(&log, &cur, 1, 135 * ms, out);
    CHECK(out[0][0].low_amp == 0 && out[1][0].low_amp == 600 && out[2][0].low_amp == 0);
    for (int i = 0; i < 100; i++) s2_log_add(&log, (136 + (uint64_t)i) * ms, 0, i & 1 ? off : on);
    s2_log_play(&log, &cur, 1, 1000 * ms, out);                         // a round long after: caught up
    CHECK(cur.end == 995 * ms && out[2][0].low_amp == 0 && cur.next == log.n);
}

// ---- controllers of the test's own on a radio of its own
enum { FAKES = 3, EVENTS = 256, HEARS_REPLIES = 1 << 1 };
typedef struct {
    uint64_t address;
    uint16_t product;
    int connected, listening, silent;    // silent: it answers nothing
    int paired, described, lights;       // commands heard; the last lights
    int packets, loud;                   // vibration packets, and those not silent
    uint8_t last[S2_VIBRATE_PACKET];     // the last loud one
} Fake;
static struct {
    PlatMutex lock;
    PlatCond more;
    Fake f[FAKES];
    PlatBleEvent q[EVENTS];
    int head, count, open;
} radio;

static Fake *fake(uint64_t address) {
    for (int i = 0; i < FAKES; i++)
        if (radio.f[i].address == address) return &radio.f[i];
    return NULL;
}
static void push(PlatBleKind kind, uint64_t address, int ch, const uint8_t *d, int n) {   // under its lock
    PlatBleEvent *e = &radio.q[(radio.head + radio.count++) % EVENTS];
    *e = (PlatBleEvent){.kind = kind, .address = address, .characteristic = ch, .at = plat_now_ns(), .n = n};
    if (n) memcpy(e->data, d, (size_t)n);
    plat_cond_signal(&radio.more);
}
static int r_open(uint16_t company, uint8_t own[6], char *why, size_t cap) {
    (void)why, (void)cap;
    memcpy(own, PC, 6);
    return radio.open = company == 0x0553;
}
static int r_next(PlatBleEvent *e, uint64_t ns) {
    plat_mutex_lock(&radio.lock);
    if (!radio.count) plat_cond_wait_ns(&radio.more, &radio.lock, ns);
    int some = radio.count > 0;
    if (some) *e = radio.q[radio.head], radio.head = (radio.head + 1) % EVENTS, radio.count--;
    plat_mutex_unlock(&radio.lock);
    return some;
}
static int r_connect(uint64_t address, const char *const *uuid, int n, unsigned *found) {
    Fake *f = fake(address);
    plat_mutex_lock(&radio.lock);
    for (int i = 0; i < n; i++)
        if (i < 3 || !strcmp(uuid[i], f->product == S2_PRO ? S2_UUID_VIBRATE_PRO :
                                      f->product == S2_JOYCON_L ? S2_UUID_VIBRATE_L : S2_UUID_VIBRATE_R))
            *found |= 1u << i;
    f->connected = 1;
    plat_mutex_unlock(&radio.lock);
    return 1;
}
static int r_listen(uint64_t address, int ch) {
    plat_mutex_lock(&radio.lock);
    fake(address)->listening |= 1 << ch;
    plat_mutex_unlock(&radio.lock);
    return 1;
}
static void answer(Fake *f, const uint8_t *d) {   // a command heard: its reply, as the recorded ones start
    uint8_t r[S2_MEMORY_DATA + 0x40] = {d[0], 1, 1, d[3], 0x10, 0x78};
    int n = 12;
    if (d[0] == S2_CMD_PAIR) f->paired |= 1 << d[3];
    if (d[0] == S2_CMD_LIGHTS) f->lights = d[8];
    if (d[0] == S2_CMD_MEMORY) {
        uint32_t at = d[12] | (uint32_t)d[13] << 8 | (uint32_t)d[14] << 16;
        n = S2_MEMORY_DATA + d[8];
        r[8] = d[8];
        memset(r + S2_MEMORY_DATA, 0xff, d[8]);
        if (at == S2_AT_IDENTITY) {
            snprintf((char *)r + S2_MEMORY_DATA + 2, 16, "TEST%010u", (unsigned)f->address);
            r[S2_MEMORY_DATA + 18] = 0x7e, r[S2_MEMORY_DATA + 19] = 5;
            r[S2_MEMORY_DATA + 20] = (uint8_t)f->product, r[S2_MEMORY_DATA + 21] = (uint8_t)(f->product >> 8);
        }
        if (at == S2_AT_USER_STICK2_SDL) unhex("b2a1000880e8833ee8833e", r + S2_MEMORY_DATA);   // centre 2048, travel 1000
    }
    if (f->listening & HEARS_REPLIES) push(PLAT_BLE_VALUE, f->address, 1, r, n);
}
static int r_write(uint64_t address, int ch, const uint8_t *d, size_t n) {
    Fake *f = fake(address);
    plat_mutex_lock(&radio.lock);
    int ok = f->connected;
    if (ok && ch == 0 && !f->silent) answer(f, d);
    if (ok && ch >= 3 && n == S2_VIBRATE_PACKET) {
        static const uint8_t QUIET[S2_VIBRATE_PACKET];
        uint8_t amps[S2_VIBRATE_PACKET] = {0};
        for (int k = 0; k < 6; k++) {   // each sample's amplitudes alone
            const uint8_t *s = d + 2 + 5 * k + (k >= 3);
            amps[k] = (uint8_t)((s[1] & 0xfc) | (s[2] & 0x0f) | (s[3] & 0xc0) | s[4]);
        }
        f->packets++;
        if (memcmp(amps, QUIET, sizeof amps)) f->loud++, memcpy(f->last, d, n);
    }
    plat_mutex_unlock(&radio.lock);
    return ok;
}
static int r_describe(uint64_t address, int ch, const char *uuid, const uint8_t *d, size_t n) {
    return fake(address)->described = ch == 2 && !strcmp(uuid, S2_UUID_RATE) && n == 2 && d[0] == 0x85;
}
static void r_disconnect(uint64_t address) {
    plat_mutex_lock(&radio.lock);
    Fake *f = fake(address);
    if (f) f->connected = f->listening = 0;
    plat_mutex_unlock(&radio.lock);
}
static void r_cancel(void) {}
static void r_close(void) { radio.open = 0; }
static const S2Radio RADIO = {r_open, r_next, r_connect, r_listen, r_write, r_describe, r_disconnect, r_cancel, r_close};

static void advertise(int i, uint16_t product, int sync) {
    uint8_t d[24] = {1, 0, 3, 0x7e, 5, (uint8_t)product, (uint8_t)(product >> 8), 0, 1};
    if (!sync) memcpy(d + 10, PC, 6);
    plat_mutex_lock(&radio.lock);
    radio.f[i].address = 0xc0de00 + (uint64_t)i, radio.f[i].product = product;
    push(PLAT_BLE_ADVERT, radio.f[i].address, 0, d, sizeof d);
    plat_mutex_unlock(&radio.lock);
}
static void report(int i, uint32_t buttons, int lx, int ry, int16_t turn) {   // turn: about its z, in counts
    uint8_t d[63] = {0};
    uint32_t l = (uint32_t)lx | 2048u << 12, r = 2048u | (uint32_t)ry << 12;
    memcpy(d + 4, &buttons, 4), memcpy(d + 10, &l, 3), memcpy(d + 13, &r, 3);
    d[0x1f] = 4000 & 255, d[0x20] = 4000 >> 8, d[0x35] = 0x10;
    memcpy(d + 0x3a, &turn, 2);
    plat_mutex_lock(&radio.lock);
    push(PLAT_BLE_VALUE, radio.f[i].address, 2, d, sizeof d);
    plat_mutex_unlock(&radio.lock);
}
static void lose(int i) {
    plat_mutex_lock(&radio.lock);
    push(PLAT_BLE_GONE, radio.f[i].address, 0, NULL, 0);
    plat_mutex_unlock(&radio.lock);
}

#define EVENTUALLY(cond) do { \
    int ok_ = 0; \
    for (int i_ = 0; i_ < 1500 && !(ok_ = (cond)); i_++) plat_sleep_ns(2000000); \
    if (!ok_) CHECK(cond); \
} while (0)

static uint64_t g_t;
typedef struct { uint64_t sampling, buttons; int32_t lx, ly, rx, ry; uint32_t attr, pad; } Entry;
static Entry sampled(uint32_t lifo) {   // No1's newest entry after another sample
    Entry e = {0};
    uint64_t at;
    npad_tick(g_t += 5000000);
    hid_shmem_read(0x9a00 + lifo + 0x10, &at, 8);
    hid_shmem_read(0x9a00 + lifo + 0x20 + (uint32_t)at * 0x30 + 8, &e, sizeof e);
    return e;
}
static float turning(uint32_t lifo) {
    SixAxisState s;
    uint64_t at;
    npad_tick(g_t += 5000000);
    hid_shmem_read(0x9a00 + lifo + 0x10, &at, 8);
    hid_shmem_read(0x9a00 + lifo + 0x20 + (uint32_t)at * 0x68 + 8, &s, sizeof s);
    return s.gyro[2];
}
static void begin(void) {
    npad_test_reset();
    memset(radio.f, 0, sizeof radio.f), radio.head = radio.count = 0, g_t = 0;
    hid_npad_set_styles(0x1f);
    hid_npad_set_ids((const uint32_t[]){0, 1, 2, 3, 0x20}, 5);
    hid_npad_activate();
    CHECK(switch2_start(&RADIO));
}

// A Pro Controller 2 in Sync: paired, read, lit as player 1, vibrating with the game's own values, still when the game
// stops sending, neutral when its reports stop, gone when it is lost.
static void t_pro(Cpu *c) {
    (void)c;
    begin();
    advertise(0, S2_PRO, 1);
    EVENTUALLY(hid_npad_style(0) == 1);                                // FullKey
    CHECK_EQ(radio.f[0].paired, 1 << 1 | 1 << 2 | 1 << 3 | 1 << 4);
    CHECK(radio.f[0].described);
    char id[64], name[160];
    CHECK(switch2_listed(0, id, sizeof id, name, sizeof name) && !switch2_listed(1, NULL, 0, NULL, 0));
    CHECK(!strncmp(id, "057e:2069:s=TEST", 16) && strstr(name, "Pro Controller 2"));
    hid_npad_six_axis(0x00000003u, 1);
    report(0, S2_A | S2_ZL, 2048 + 1200, 2048 + 1000, 1000);           // the right stick by the player's calibration
    Entry e = {0};
    EVENTUALLY((e = sampled(0x28)).buttons & 1);
    CHECK((e.buttons & 0x1ff) == (1 | 1 << 8) && e.lx > 32000 && e.ry > 32000);
    CHECK(near_to(turning(0x1758), 1000 * 0.0607f / 360, 1e-3f));
    EVENTUALLY(radio.f[0].lights == 1);
    const PadVibration v = {0.5f, 160, 0, 320}, none = {0, 160, 0, 320};
    CHECK_EQ(hid_npad_vibrate(0x00000003u, &v), 1);
    CHECK_EQ(hid_npad_vibrate(0x00010003u, &none), 1);
    EVENTUALLY(radio.f[0].loud > 0);
    uint64_t left = 0, right = 0;
    memcpy(&left, radio.f[0].last + 2 + 10, 5), memcpy(&right, radio.f[0].last + 18 + 10, 5);
    CHECK((left & 1023) == 385 && (left >> 10 & 1023) == 501 && (right >> 10 & 1023) == 0);
    plat_sleep_ns(400000000);
    int loud = radio.f[0].loud, packets = radio.f[0].packets;
    plat_sleep_ns(100000000);
    CHECK(radio.f[0].loud == loud && radio.f[0].packets == packets);   // silent, and no packets for nothing
    EVENTUALLY(!sampled(0x28).buttons);                                // no report for half a second
    lose(0);
    EVENTUALLY(hid_npad_style(0) == 0);
    CHECK(!switch2_listed(0, NULL, 0, NULL, 0) && !radio.f[0].connected);
    advertise(0, S2_PRO, 0);                                           // a button press calls this PC again
    radio.f[0].paired = 0;
    EVENTUALLY(hid_npad_style(0) == 1);
    CHECK_EQ(radio.f[0].paired, 0);
    switch2_stop();
    CHECK(hid_npad_style(0) == 0 && !radio.f[0].connected && !radio.open);
    npad_test_reset();
}

// Two Joy-Cons are one player, each with its motion and its side's vibration; the one left behind stays that player's.
static void t_joycons(Cpu *c) {
    (void)c;
    begin();
    advertise(0, S2_JOYCON_R, 0);
    EVENTUALLY(hid_npad_style(0) != 0);
    advertise(1, S2_JOYCON_L, 0);
    char id[64];
    EVENTUALLY(switch2_listed(0, id, sizeof id, NULL, 0) && !strncmp(id, "057e:2068:s=TEST", 16));
    CHECK(!switch2_listed(1, NULL, 0, NULL, 0));
    EVENTUALLY(hid_npad_style(0) == 4);                                // JoyDual, one player
    CHECK_EQ(hid_npad_style(1), 0);
    report(0, S2_A, 0, 2048, 500);                                     // a Joy-Con's other stick is not its own
    report(1, S2_LEFT | S2_SL_L, 2048, 0, -500);
    Entry e = {0};
    EVENTUALLY(((e = sampled(0x6c8)).buttons & (1 | 1 << 12)) == (1 | 1 << 12));
    CHECK(e.lx == 0 && e.ry == 0);
    hid_npad_six_axis(0x00000005u, 1), hid_npad_six_axis(0x00010005u, 1);
    CHECK(turning(0x2568) < -0.05f && turning(0x2c70) > 0.05f);
    const PadVibration v = {0.5f, 160, 0, 320};
    CHECK_EQ(hid_npad_vibrate(0x00000005u, &v), 1);                    // the left side alone
    EVENTUALLY(radio.f[1].loud > 0);
    CHECK_EQ(radio.f[0].loud, 0);
    lose(0);
    EVENTUALLY(switch2_listed(0, id, sizeof id, NULL, 0) && !strncmp(id, "057e:2067:s=TEST", 16));
    EVENTUALLY(hid_npad_style(0) == 4);
    CHECK(radio.f[1].connected && !radio.f[0].connected);
    report(1, S2_UP, 2048, 0, 0);
    EVENTUALLY((e = sampled(0x6c8)).buttons & 1 << 13);
    CHECK_EQ(e.ry, 0);
    switch2_stop();
    npad_test_reset();
}

// One that answers nothing holds nobody back: the other's readings arrive meanwhile, and it is let go.
static void t_mute(Cpu *c) {
    (void)c;
    begin();
    advertise(0, S2_PRO, 0);
    EVENTUALLY(hid_npad_style(0) == 1);
    radio.f[1].silent = 1;
    advertise(1, S2_PRO, 1);
    EVENTUALLY(radio.f[1].connected);
    uint64_t t0 = plat_now_ns();
    report(0, S2_B, 2048, 2048, 0);
    EVENTUALLY(sampled(0x28).buttons & 2);
    CHECK(plat_now_ns() - t0 < 500000000);
    CHECK(radio.f[1].connected);                                       // still waiting for it
    EVENTUALLY(!radio.f[1].connected);
    CHECK(radio.f[0].connected && !switch2_listed(1, NULL, 0, NULL, 0));
    advertise(1, S2_PRO, 1);                                           // not again at once
    plat_sleep_ns(100000000);
    CHECK(!radio.f[1].connected);
    switch2_stop();
    npad_test_reset();
}

// The same Pro Controller 2 through the platform's Bluetooth, played by tests/fake_bluez.py (Linux): only that script
// asks for it.
static void t_bluez(Cpu *c) {
    (void)c;
    if (!getenv("MTF_FAKE_BLUEZ")) return;
    npad_test_reset();
    g_t = 0;
    hid_npad_set_styles(0x1f);
    hid_npad_set_ids((const uint32_t[]){0, 1, 2, 3, 0x20}, 5);
    hid_npad_activate();
    CHECK(switch2_start(&S2_BLUETOOTH));
    EVENTUALLY(hid_npad_style(0) == 1);
    EVENTUALLY((sampled(0x28).buttons & 0x1ff) == (1 | 1 << 8));
    const PadVibration v = {0.5f, 160, 0, 320};
    CHECK_EQ(hid_npad_vibrate(0x00000003u, &v), 1);
    EVENTUALLY(hid_npad_style(0) == 0);   // the script ends the connection once it has felt that
    EVENTUALLY(hid_npad_style(0) == 1);   // and the controller calls again
    switch2_stop();
    npad_test_reset();
}

const SelfTest st_switch2[] = {
    {"input-switch2-reports", NULL, t_reports},
    {"input-switch2-commands", NULL, t_commands},
    {"input-switch2-calibration", NULL, t_calibration},
    {"input-switch2-motion", NULL, t_motion},
    {"input-switch2-vibration", NULL, t_vibration},
    {"input-switch2-pro", NULL, t_pro},
    {"input-switch2-joycons", NULL, t_joycons},
    {"input-switch2-mute", NULL, t_mute},
    {"input-switch2-bluez", NULL, t_bluez},
    {NULL, NULL, NULL},
};
