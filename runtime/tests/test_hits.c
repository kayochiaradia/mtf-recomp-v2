// Self-tests of what the runtime adds to a player's hits: the match's events read from a state built here (no game),
// the vibration's pulses through the npads to synthetic controllers, and the triggers behind a fake bridge.
// doc: docs/dev/reference/input.md#hit-vibration
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_menu.h"
#include "base/step_rate.h"
#include "input/hit_triggers.h"
#include "input/pad_buttons.h"
#include "input/pad_speaker.h"
#include "input/hit_vibration.h"
#include "input/match_events.h"
#include "input/npad.h"
#include "platform/platform.h"
#include "selftest.h"

#define MS 1000000ull

// ---- a match's state: the fields the reader knows, at the offsets docs/dev/game/match.md gives
typedef struct {
    uint8_t players[MATCH_PLAYERS * MATCH_PLAYER_BYTES], state[0x1030], rules[0x860], ball[0x144];
} Match;
static void put32(uint8_t *p, int32_t v) { memcpy(p, &v, 4); }
static void putf(uint8_t *p, float v) { memcpy(p, &v, 4); }
static uint8_t *pl(Match *m, int n) { return m->players + n * MATCH_PLAYER_BYTES; }
static MatchView view(const Match *m) { return (MatchView){m->players, m->state, m->rules, m->ball, 64}; }

// Singles: player 0 on npad 0 against the computer; slots 2 and 3 as the game leaves them (npad 0, no computer).
static void match_new(Match *m) {
    memset(m, 0, sizeof *m);
    m->state[0x1028] = 4;
    put32(m->rules + 0x85C, 1 << 11);
    m->rules[0x30E] = 6, m->rules[0x30F] = 7;   // slot 0: ZL a lob, ZR a drop shot
    pl(m, 1)[0x478] = 1, pl(m, 1)[0xB25] = 0xff, pl(m, 1)[0xB20] = 1;
    put32(m->ball + 0x100, -1);
}
static void ball_hit(Match *m, int by, int shot, float kmh) {
    int32_t hits;
    memcpy(&hits, m->ball + 0x140, 4);
    put32(m->ball + 0x140, hits + 1), put32(m->ball + 0xFC, shot);
    m->ball[0x118] = (uint8_t)by, m->ball[0x119] = (uint8_t)!by;
    putf(m->ball + 0x20, 0), putf(m->ball + 0x24, kmh / 216 * 0.6f), putf(m->ball + 0x28, kmh / 216 * -0.8f);
}
static char g_why[64];
static void why(void *ctx, const MatchEvent *e, const char *reason) {
    (void)ctx, (void)e;
    snprintf(g_why, sizeof g_why, "%s", reason);
}
static int scan(const Match *m, MatchSnap *s, MatchEvent *e) {
    MatchView v = view(m);
    g_why[0] = 0;
    return match_events_scan(&v, s, e, 4, why, NULL);
}

enum { BTN_A = 1, BTN_Y = 1 << 3, ZL = 1 << 8, ZR = 1 << 9 };   // the game's buttons

static void t_scan(Cpu *c) {
    (void)c;
    static Match m;
    MatchSnap s = {0};
    MatchEvent e[4];
    match_new(&m);
    CHECK_EQ(scan(&m, &s, e), 0);
    // a rally: one event a hit, the person's alone
    for (int k = 0; k < 6; k++) {
        ball_hit(&m, k & 1, 3, 100);
        CHECK_EQ(scan(&m, &s, e), !(k & 1));
        if (k & 1) CHECK(!strcmp(g_why, "computer"));
        else CHECK(e[0].kind == MATCH_HIT && e[0].player == 0 && e[0].npad == 0 && e[0].shot == 3 &&
                   fabsf(e[0].kmh - 100) < 0.1f && !e[0].fever && !e[0].charge && !e[0].buttons);
        CHECK_EQ(scan(&m, &s, e), 0);   // once
    }
    // the replay: the count goes back and up again, and the step play comes back on only takes the state in
    m.state[0xFD5] = 1, m.state[0x1028] = 11;
    put32(m.ball + 0x140, 4);
    CHECK_EQ(scan(&m, &s, e), 0);
    ball_hit(&m, 0, 3, 100);
    CHECK_EQ(scan(&m, &s, e), 0);
    CHECK(!strcmp(g_why, "replay"));
    m.state[0xFD5] = 0, m.state[0x1028] = 4;
    ball_hit(&m, 0, 3, 100);
    CHECK_EQ(scan(&m, &s, e), 0);
    ball_hit(&m, 0, 3, 100);
    CHECK_EQ(scan(&m, &s, e), 1);
    // no phase but play tells of anything
    static const uint8_t PHASES[] = {0, 2, 3, 5, 10, 11, 0x13};
    for (size_t k = 0; k < sizeof PHASES; k++) {
        m.state[0x1028] = PHASES[k];
        scan(&m, &s, e);
        ball_hit(&m, 0, 3, 100);
        CHECK_EQ(scan(&m, &s, e), 0);
    }
    m.state[0x1028] = 4;
    scan(&m, &s, e);
    put32(m.ball + 0x140, 0);                    // a new point
    CHECK_EQ(scan(&m, &s, e), 0);
    ball_hit(&m, 0, 1, 100), ball_hit(&m, 0, 1, 100);   // two in a step: not a step of play we know
    CHECK_EQ(scan(&m, &s, e), 0);
    ball_hit(&m, 0, 1, 100);
    CHECK_EQ(scan(&m, &s, e), 1);
    ball_hit(&m, 9, 1, 100);
    CHECK(scan(&m, &s, e) == 0 && !strcmp(g_why, "no such player"));
    pl(&m, 0)[0xB25] = 0xff;
    ball_hit(&m, 0, 1, 100);
    CHECK(scan(&m, &s, e) == 0 && !strcmp(g_why, "no pad"));
    pl(&m, 0)[0xB25] = 0;
    ball_hit(&m, 0, 1, NAN);
    CHECK(scan(&m, &s, e) == 1 && e[0].kmh == 0);
    // a block that is not there: nothing, and the step after only takes the state in
    MatchView none = view(&m);
    none.ball = NULL;
    CHECK_EQ(match_events_scan(&none, &s, e, 4, why, NULL), 0);
    ball_hit(&m, 0, 1, 100);
    CHECK_EQ(scan(&m, &s, e), 0);
}

static void t_shots(void) {
    static Match m;
    MatchSnap s = {0};
    MatchEvent e[4];
    match_new(&m);
    uint8_t *p = pl(&m, 0);
    scan(&m, &s, e);
    // a serve's rating is seen before the contact and gone on its step; the hit after it has none
    m.state[0xFCF] = 2;
    scan(&m, &s, e);
    m.state[0xFCF] = 0;
    for (int k = 0; k < 8; k++) scan(&m, &s, e);
    ball_hit(&m, 0, 0x22, 150);
    CHECK(scan(&m, &s, e) == 1 && e[0].serve_rating == 2);
    ball_hit(&m, 0, 3, 150);
    CHECK(scan(&m, &s, e) == 1 && e[0].serve_rating == 0);
    m.state[0xFCF] = 2;
    scan(&m, &s, e);
    m.state[0xFCF] = 0, m.state[0x1028] = 5;     // the point ends without the contact
    scan(&m, &s, e);
    m.state[0x1028] = 4;
    scan(&m, &s, e);
    ball_hit(&m, 0, 0x22, 150);
    CHECK(scan(&m, &s, e) == 1 && e[0].serve_rating == 0);
    // a charge on ZL: full once, and the shot has the charge of the step its swing starts
    put32(p + 0x90, 1 << 8);
    p[0xDC] = 1;
    int full = 0;
    for (int k = 1; k <= 25; k++) {
        putf(p + 0xE0, (float)k), p[0xEA] = k >= 20;
        int n = scan(&m, &s, e);
        full += n;
        if (n) CHECK(e[0].kind == MATCH_CHARGE_FULL && k == 20 && e[0].npad == 0);
    }
    CHECK_EQ(full, 1);
    MatchView v = view(&m);
    MatchHold h;
    match_events_hold_scan(&v, &h);
    CHECK(h.in_play && h.p[0].held && h.p[0].buttons == ZL && h.p[0].charge == 25 && h.p[0].full && !h.p[1].held);
    m.rules[0x30E] = 0xff;                       // ZL is no shot: another button holds it
    match_events_hold_scan(&v, &h);
    CHECK(h.in_play && h.p[0].held && !h.p[0].buttons);
    m.rules[0x30E] = 6;
    p[0xDC] = 2, put32(p + 0x90, 0), putf(p + 0xE0, 32), p[0xEA] = 0;
    CHECK_EQ(scan(&m, &s, e), 0);
    putf(p + 0xE0, 49);
    ball_hit(&m, 0, 0x1C, 70);
    CHECK(scan(&m, &s, e) == 1 && e[0].charge == 32 && e[0].charged && e[0].buttons == ZL);
    p[0xDC] = 0;
    scan(&m, &s, e);
    p[0xDC] = 2;                                 // a shot at once, nothing charged; a Fever one
    scan(&m, &s, e);
    put32(m.ball + 0x100, 3);
    ball_hit(&m, 0, 3, 170);
    CHECK(scan(&m, &s, e) == 1 && !e[0].charge && !e[0].charged && !e[0].buttons && e[0].fever);
    // a tap is remembered for 20 game steps, which are 40 steps at 120 a second
    for (int worth = 64; worth >= 32; worth /= 2)
        for (int late = 0; late < 2; late++) {
            match_new(&m), s = (MatchSnap){0};
            MatchView v2 = view(&m);
            v2.worth = worth;
            put32(p + 0x90, ZL), match_events_scan(&v2, &s, e, 4, NULL, NULL), put32(p + 0x90, 0);
            for (int k = 0; k < 20 * 64 / worth + late; k++) match_events_scan(&v2, &s, e, 4, NULL, NULL);
            p[0xDC] = 2, ball_hit(&m, 0, 4, 60);
            CHECK(match_events_scan(&v2, &s, e, 4, NULL, NULL) == 1 && e[0].buttons == (late ? 0 : ZL));
        }
}

// ---- the run's side: a match in guest memory, the readers' queues, the guards
static int g_online;
static int online(void) { return g_online; }
typedef struct { uint64_t players, state, rules, list, entries, ball; } Guest;
static Guest g_guest;
static void guest_put(const Match *m) {
    if (!g_guest.players) {
        g_guest.players = st_alloc(0x4000), g_guest.state = st_alloc(0x2000), g_guest.rules = st_alloc(0x1000);
        g_guest.list = st_alloc(0x1000), g_guest.entries = st_alloc(0x1000), g_guest.ball = st_alloc(0x1000);
        *(uint64_t *)(uintptr_t)g_guest.list = g_guest.entries;
        *(uint64_t *)(uintptr_t)g_guest.entries = g_guest.ball;
    }
    memcpy((void *)(uintptr_t)g_guest.players, m->players, sizeof m->players);
    memcpy((void *)(uintptr_t)g_guest.state, m->state, sizeof m->state);
    memcpy((void *)(uintptr_t)g_guest.rules, m->rules, sizeof m->rules);
    memcpy((void *)(uintptr_t)g_guest.ball, m->ball, sizeof m->ball);
}
static void step(const Match *m) {
    guest_put(m);
    match_events_step(g_guest.players, g_guest.state, g_guest.rules, g_guest.list);
}
static int drain(MatchReader r) {
    MatchEvent e;
    int n = 0;
    while (match_events_next(r, &e)) n++;
    return n;
}

static void t_match_events(Cpu *c) {
    t_scan(c);
    t_shots();
    static Match m;
    match_events_test_reset();
    match_events_set_net(online);
    match_new(&m);
    step(&m);
    ball_hit(&m, 0, 3, 100), step(&m);
    MatchEvent e;
    CHECK(match_events_next(MATCH_READER_VIBRATION, &e) && e.kind == MATCH_HIT && e.ns);
    CHECK(!match_events_next(MATCH_READER_VIBRATION, &e));
    CHECK_EQ(drain(MATCH_READER_TRIGGERS), 1);   // each reader has its own
    g_online = 1;
    ball_hit(&m, 0, 3, 100), step(&m);
    CHECK_EQ(drain(MATCH_READER_VIBRATION), 0);
    g_online = 0;
    put32(m.rules + 0x85C, 0);                   // the game's own Vibration option off
    ball_hit(&m, 0, 3, 100), step(&m);
    CHECK_EQ(drain(MATCH_READER_VIBRATION), 0);
    put32(m.rules + 0x85C, 1 << 11);
    for (int k = 0; k < MATCH_QUEUE + 5; k++) ball_hit(&m, 0, 3, 100), step(&m);
    CHECK_EQ(drain(MATCH_READER_VIBRATION), MATCH_QUEUE);   // full: the newest are let go
    // no ball, and addresses with nothing there
    *(uint64_t *)(uintptr_t)g_guest.entries = 0;
    ball_hit(&m, 0, 3, 100), step(&m);
    match_events_step(8, 8, 8, 8);
    match_events_step(0, 0, 0, 0);
    CHECK_EQ(drain(MATCH_READER_VIBRATION), 0);
    *(uint64_t *)(uintptr_t)g_guest.entries = g_guest.ball;
    match_events_test_reset();
}

// ---- the pulses on the controllers
typedef struct { PadState s; PadVibration v[2]; int count; float peak; PadVibLaw law; } Pad;
static void pad_sample(PadDevice *d, uint64_t t, PadState *out) { (void)t, *out = ((Pad *)d->state)->s; }
static void pad_vibrate(PadDevice *d, int side, const PadVibration *v) {
    Pad *p = d->state;
    p->v[side] = *v, p->count++;
    if (v->amp_low > p->peak) p->peak = v->amp_low;
    if (v->amp_high > p->peak) p->peak = v->amp_high;
}
static PadVibLaw pad_law(const PadDevice *d) { return ((const Pad *)d->state)->law; }
static void pad_make(PadDevice *d, Pad *p, const char *name) {
    *p = (Pad){.s = {.connected = 1, .battery = PAD_BATTERY_UNKNOWN}};
    *d = (PadDevice){.name = name, .kind = PAD_KIND_FULL, .vibration = PAD_VIB_RUMBLE, .sample = pad_sample,
                     .vibrate = pad_vibrate, .vib_law = pad_law, .state = p};
}
static void seats(void) {
    static const uint32_t IDS[] = {0, 1, 2, 3};
    hid_npad_set_styles(0x1f);
    hid_npad_set_ids(IDS, 4);
    hid_npad_activate();
}
#define HANDLE(npad, side) (3u | (uint32_t)(npad) << 8 | (uint32_t)(side) << 16)   // FullKey
static int same(const PadVibration *a, const PadVibration *b) { return !memcmp(a, b, sizeof *a); }
static void option(const char *key, const char *value) {
    char text[128];
    int r = cfg_menu_set(cfg_main(), cfg_menu_row(cfg_main(), key), value, text, sizeof text);
    CHECK(r == CFG_SET_DONE || r == CFG_SET_SAME);
}
static const PadVibration STILL = {0, 160, 0, 320};

// What the DualSense plays for an amplitude, by RenHDrum 0.9.1 (nx2.rs mode2_amp).
static float dualsense(float a) { return a <= 0.001f ? 0 : fminf(1, 3.5f * powf(a, 0.75f)); }

// Each stronger than the one before: the owner's test of 2026-12-30 felt no difference between any of them.
static void t_strengths(void) {
    static const MatchEvent HITS[] = {
        {.shot = 4, .kmh = 48},                                  // a soft lob
        {.shot = 0x27, .kmh = 57},                               // a reach
        {.shot = 2, .kmh = 80},                                  // a slice
        {.shot = 1, .kmh = 100},                                 // a topspin
        {.shot = 3, .kmh = 125},                                 // a flat
        {.shot = 6, .kmh = 110, .charge = 40, .charged = 1},     // a full charge
        {.shot = 0x1E, .kmh = 170, .charge = 40, .charged = 1},  // a smash with one
    };
    float last = 0, first = 0;
    int ms = 0;
    for (size_t k = 0; k < sizeof HITS / sizeof *HITS; k++) {
        HitPulse p;
        CHECK(hit_vibration_pulse_for(&HITS[k], &p) && p.taps == 1);
        float low = hit_vibration_amp(PAD_LAW_DUALSENSE, p.tap[0].low);
        float high = hit_vibration_amp(PAD_LAW_DUALSENSE, p.tap[0].high);
        float felt = dualsense(low) + dualsense(high);           // as the controller plays it
        CHECK(fabsf(felt - hit_vibration_level(&HITS[k])) < 0.01f);
        CHECK(felt > last + 0.05f && p.tap[0].ms > ms);
        if (!k) first = felt;
        last = felt, ms = p.tap[0].ms;
    }
    CHECK(first < 0.15f && last > 0.99f && ms == 120);
    // the same shot: a faster ball, a longer charge, a full one
    MatchEvent e = {.shot = 1, .kmh = 60};
    float slow = hit_vibration_level(&e);
    e.kmh = 160;
    float fast = hit_vibration_level(&e);
    e.charge = 30;
    float some = hit_vibration_level(&e);
    e.charge = 40, e.charged = 1;
    CHECK(fast > slow + 0.3f && some > fast + 0.05f && hit_vibration_level(&e) > some + 0.1f);
    e = (MatchEvent){.shot = 4, .kmh = 48, .fever = 1};
    CHECK(hit_vibration_level(&e) == 1);
    CHECK(fabsf(hit_vibration_amp(PAD_LAW_LINEAR, 0.4f) - 0.4f) < 1e-6f);
    CHECK(hit_vibration_amp(PAD_LAW_MOTORS, 2) < 0.65f);
}

static void t_pulses(void) {
    HitPulse p;
    MatchEvent flat = {.kind = MATCH_HIT, .shot = 3, .kmh = 170};
    CHECK(hit_vibration_pulse_for(&flat, &p) && p.taps == 1 && p.tap[0].freq_low == 100);
    CHECK(p.tap[0].low > 2 * p.tap[0].high);
    float hard = p.tap[0].low + p.tap[0].high;
    CHECK(fabsf(hard - 0.78f) < 1e-3f && p.tap[0].ms == 98);
    flat.serve_rating = 2, flat.shot = 0x22;
    CHECK(hit_vibration_pulse_for(&flat, &p) && p.taps == 2 && p.tap[1].at_ms == 140 && p.tap[1].low == 0);
    flat.serve_rating = 0, flat.fever = 1;
    CHECK(hit_vibration_pulse_for(&flat, &p) && p.taps == 2 && p.tap[1].at_ms == 150);
    CHECK(fabsf(p.tap[0].low + p.tap[0].high - 1) < 1e-3f);
    flat.fever = 0, flat.shot = 3;
    option("hit-vibration-strength1", "50");
    CHECK(hit_vibration_pulse_for(&flat, &p) && fabsf(p.tap[0].low + p.tap[0].high - hard / 2) < 1e-3f);
    option("hit-vibration-strength1", "0");
    CHECK(!hit_vibration_pulse_for(&flat, &p));
    option("hit-vibration-strength1", "100");
    MatchEvent full = {.kind = MATCH_CHARGE_FULL};
    CHECK(hit_vibration_pulse_for(&full, &p) && p.tap[0].ms == 25 && p.tap[0].low == 0);
    option("hit-vibration", "0");                 // the switch over the players' own
    CHECK(!hit_vibration_pulse_for(&flat, &p) && !hit_vibration_pulse_for(&full, &p));
    option("hit-vibration", "1");
    option("hit-vibration-charge", "0");
    CHECK(hit_vibration_pulse_for(&flat, &p) && !hit_vibration_pulse_for(&full, &p));
    option("hit-vibration-charge", "1");
    option("hit-vibration2", "0");
    flat.npad = 1;
    CHECK(!hit_vibration_pulse_for(&flat, &p));
    option("hit-vibration2", "1");
    CHECK(hit_vibration_pulse_for(&flat, &p));
    flat.npad = 6;                                // no options for that npad
    CHECK(!hit_vibration_pulse_for(&flat, &p));
}

static void t_hit_vibration(Cpu *c) {
    (void)c;
    npad_test_reset(), match_events_test_reset();
    t_strengths(), t_pulses();
    static Match m;
    static Pad a, b;
    static PadDevice da, db;
    pad_make(&da, &a, "one"), pad_make(&db, &b, "two");
    npad_device_add(&da, NPAD_JOIN_OWN), npad_device_add(&db, NPAD_JOIN_OWN);
    seats();
    match_new(&m);
    pl(&m, 1)[0x478] = 0, pl(&m, 1)[0xB25] = 1;   // two people
    step(&m);
    uint64_t t = 1000 * MS;
    npad_tick(t);
    // no pulse: the game's value as it came
    PadVibration v = {0.31f, 77.7f, 0.02f, 411.1f}, zero = STILL;
    CHECK(hid_npad_vibrate(HANDLE(0, 0), &v) && same(&a.v[0], &v));
    CHECK(hid_npad_vibrate(HANDLE(0, 0), &zero) && same(&a.v[0], &zero));
    // player 1's hit: the whole pulse from the rounds alone, on both sides of that controller only, then neutral
    int others = b.count;
    a.count = 0, a.peak = 0;
    ball_hit(&m, 0, 3, 170), step(&m);
    npad_tick(t += 4 * MS);
    CHECK(fabsf(a.v[0].amp_low - 0.585f) < 1e-3f && a.v[0].freq_low == 100 && same(&a.v[0], &a.v[1]));
    float before = a.v[0].amp_low;
    npad_tick(t += 4 * MS);
    CHECK(a.v[0].amp_low == before);             // whole for its first third
    for (int k = 0; k < 9; k++) npad_tick(t += 4 * MS);
    CHECK(a.v[0].amp_low < before && a.v[0].amp_low > 0);
    // over the game's values, by band: a stronger one stays, a weaker one gives way
    PadVibration strong = {0.9f, 200, 0.001f, 300};
    CHECK(hid_npad_vibrate(HANDLE(0, 1), &strong));
    CHECK(a.v[1].amp_low == 0.9f && a.v[1].freq_low == 200 && a.v[1].amp_high > 0.1f && a.v[1].freq_high == 250);
    npad_tick(t += 4 * MS);
    CHECK(a.v[1].amp_low == 0.9f && a.v[1].amp_high > 0.1f && a.v[0].amp_low < 0.9f);
    CHECK(hid_npad_vibrate(HANDLE(0, 1), &zero));
    while (t < 1110 * MS) npad_tick(t += 4 * MS);
    CHECK(same(&a.v[0], &zero) && same(&a.v[1], &zero));
    int done = a.count;
    npad_tick(t += 4 * MS);
    CHECK(a.count == done && b.count == others);
    // player 2's: on player 2's; on motors it lasts longer
    b.law = PAD_LAW_MOTORS;
    ball_hit(&m, 1, 3, 170), step(&m);
    npad_tick(t += 4 * MS);
    CHECK(fabsf(b.v[0].amp_low - hit_vibration_amp(PAD_LAW_MOTORS, 0.846f * 0.75f)) < 2e-3f && a.count == done);
    npad_tick(t += 140 * MS);
    CHECK(b.v[0].amp_low > 0);
    npad_tick(t += 20 * MS);
    CHECK(same(&b.v[0], &zero));
    // a new pulse takes the old one's place; the best serve's second tap comes 140 ms after
    ball_hit(&m, 0, 3, 170), step(&m);
    npad_tick(t += 4 * MS);
    m.state[0xFCF] = 2, step(&m), m.state[0xFCF] = 0;
    ball_hit(&m, 0, 0x22, 48), step(&m);
    npad_tick(t += 4 * MS);
    CHECK(a.v[0].amp_low < 0.5f && a.v[0].amp_low > 0.4f);
    npad_tick(t += 132 * MS);
    CHECK(same(&a.v[0], &zero));
    npad_tick(t += 10 * MS);
    CHECK(a.v[0].amp_low == 0 && a.v[0].amp_high > 0.04f);
    npad_tick(t += 40 * MS);
    CHECK(same(&a.v[0], &zero) && !hit_vibration_active(0));
    // the master switch: nothing, and nothing kept for later
    option("vibration", "0");
    done = a.count;
    ball_hit(&m, 0, 3, 170), step(&m);
    npad_tick(t += 4 * MS);
    option("vibration", "1");
    npad_tick(t += 4 * MS);
    CHECK_EQ(a.count, done);
    npad_device_remove(&da), npad_device_remove(&db);
    npad_test_reset(), match_events_test_reset();
}

// ---- the triggers: what the controller is sent, by a sink that keeps it
typedef struct { int n, own, refuse; uint8_t last[TRIGGER_REPORT]; const void *pad; } Sink;
static int sink_send(void *ctx, void *pad, const uint8_t r[TRIGGER_REPORT]) {
    Sink *k = ctx;
    k->n++, k->pad = pad;
    if (k->refuse) return 0;
    if (r[0] & 4) memcpy(k->last + 10, r + 10, 11);
    if (r[0] & 8) memcpy(k->last + 21, r + 21, 11);
    CHECK(!(r[0] & ~12) && !r[1]);                // nothing but the triggers is enabled
    return 1;
}
static void sink_own(void *ctx, int on) { ((Sink *)ctx)->own = on; }
static int l2(const Sink *k) { return k->last[21]; }
static int r2(const Sink *k) { return k->last[10]; }
static int strength(const Sink *k, int at) { return (k->last[at + 3] & 7) + 1; }   // of the first zone

static void t_hit_triggers(Cpu *c) {
    (void)c;
    npad_test_reset(), match_events_test_reset();
    enum { OFF = 0x05, LOAD = 0x21, SHAKE = 0x26 };
    static Match m;
    static Pad a, b;
    static PadDevice da, db;
    Sink k = {0};
    uint64_t t = 1000 * MS;
    pad_make(&da, &a, "one"), pad_make(&db, &b, "two");
    hit_triggers_start(&(TriggerSink){.ctx = &k, .send = sink_send, .own = sink_own});
    npad_device_add(&da, NPAD_JOIN_OWN), npad_device_add(&db, NPAD_JOIN_OWN);
    hit_triggers_add(&da, &a), hit_triggers_add(&db, &b);
    seats();
    match_new(&m);
    pl(&m, 1)[0x478] = 0, pl(&m, 1)[0xB25] = 1;   // two people, each with a DualSense
    uint8_t *p = pl(&m, 0);
    step(&m);
    put32(p + 0x90, ZL), p[0xDC] = 1, putf(p + 0xE0, 10);
    step(&m), hit_triggers_round(t);
    CHECK(k.n == 0 && !k.own);                    // off by default
    p[0xDC] = 0, put32(p + 0x90, 0);
    for (int i = 0; i < 25; i++) step(&m);
    option("hit-triggers", "1");
    // a face button charges and hits, softly and hard, full and not: neither trigger is ever sent a thing
    put32(p + 0x90, BTN_Y), p[0xDC] = 1;
    for (int i = 1; i <= 40; i++) {
        putf(p + 0xE0, (float)i), p[0xEA] = i == 40;
        step(&m), hit_triggers_round(t += 2 * MS);
    }
    CHECK(k.own && k.n == 0);
    p[0xDC] = 2, p[0xEA] = 0, step(&m);
    ball_hit(&m, 0, 8, 160), step(&m), hit_triggers_round(t += 2 * MS);
    CHECK_EQ(k.n, 0);
    put32(p + 0x90, ZL | BTN_A), step(&m);        // L2 only held along with a face button's shot
    ball_hit(&m, 0, 1, 120), step(&m), hit_triggers_round(t += 2 * MS);
    CHECK_EQ(k.n, 0);
    put32(p + 0x90, ZL), p[0xDC] = 0, step(&m);   // L2 pressed, but the shot is a topspin: not L2's
    p[0xDC] = 2, ball_hit(&m, 0, 1, 120), step(&m), hit_triggers_round(t += 2 * MS);
    CHECK_EQ(k.n, 0);
    // a lob charging on ZL: L2 alone, on that player's controller alone, and R2 still to the end
    p[0xDC] = 1, putf(p + 0xE0, 10), step(&m), hit_triggers_round(t += 2 * MS);
    CHECK(k.n == 1 && k.pad == &a && l2(&k) == LOAD && !r2(&k) && strength(&k, 21) == 2);
    hit_triggers_round(t += 2 * MS);
    CHECK_EQ(k.n, 1);                             // sent on a change only
    putf(p + 0xE0, 39), step(&m), hit_triggers_round(t += 2 * MS);
    CHECK(k.n == 2 && strength(&k, 21) == 7);
    p[0xEA] = 1, step(&m), hit_triggers_round(t += 2 * MS);
    CHECK(l2(&k) == SHAKE && k.last[21 + 9] == 30);   // full: a short shake, then the hardest load
    hit_triggers_round(t += 60 * MS);
    CHECK(l2(&k) == LOAD && strength(&k, 21) == 8);
    p[0xDC] = 2, put32(p + 0x90, 0), step(&m), hit_triggers_round(t += 2 * MS);
    CHECK_EQ(l2(&k), OFF);
    ball_hit(&m, 0, 4, 60), step(&m), hit_triggers_round(t += 2 * MS);   // let go before the contact: still L2's
    CHECK(l2(&k) == SHAKE && !r2(&k) && strength(&k, 21) >= 6);
    p[0xDC] = 0, p[0xEA] = 0;
    step(&m), hit_triggers_round(t += 200 * MS);
    CHECK_EQ(l2(&k), OFF);
    int n = k.n;
    hit_triggers_round(t += 100 * MS), hit_triggers_round(t += 100 * MS);
    CHECK_EQ(k.n, n + 1);                         // let go twice, no more
    // a drop shot on ZR, tapped: R2 alone, and softer than a charged one
    put32(p + 0x90, ZR), step(&m), put32(p + 0x90, 0), step(&m);
    p[0xDC] = 2, step(&m);
    ball_hit(&m, 0, 5, 60), step(&m), hit_triggers_round(t += 2 * MS);
    CHECK(l2(&k) == OFF && r2(&k) == SHAKE && strength(&k, 10) < 6);
    // the next shot is a face button's: the shake left over ends with it
    put32(p + 0x90, BTN_A), ball_hit(&m, 0, 1, 150), step(&m), hit_triggers_round(t += 2 * MS);
    CHECK(l2(&k) == OFF && r2(&k) == OFF);
    put32(p + 0x90, 0), p[0xDC] = 0, step(&m), hit_triggers_round(t += 200 * MS);
    // the player's own layout: the game's ZL is on the controller's A, and its A on L2
    PadLayout usual = pad_layout_now();
    da.own_layout = 1, pad_layout_set(pad_layout_bind(PAD_LAYOUT_USUAL, 8, 0)), n = k.n;
    put32(p + 0x90, ZL), p[0xDC] = 1, putf(p + 0xE0, 20), step(&m), hit_triggers_round(t += 2 * MS);
    CHECK_EQ(k.n, n);
    put32(p + 0x90, BTN_A), step(&m), hit_triggers_round(t += 2 * MS);
    CHECK(l2(&k) == LOAD && r2(&k) == OFF);
    pad_layout_set(usual), da.own_layout = 0, p[0xDC] = 0, put32(p + 0x90, 0);
    step(&m), hit_triggers_round(t += 200 * MS);
    // the other player's, on the other controller
    uint8_t *q = pl(&m, 1);
    q[0xB20] = 0, put32(q + 0x90, ZR);
    q[0xDC] = 1, putf(q + 0xE0, 40), step(&m), hit_triggers_round(t += 200 * MS);
    CHECK(k.pad == &b && l2(&k) == OFF && r2(&k) == LOAD);
    // the settings menu over the match, which steps on behind it with the charge half made: both let go, and back after
    step_rate_focus(0), step(&m), hit_triggers_round(t += 2 * MS);
    MatchHold h;
    match_events_hold(&h);
    CHECK(!h.in_play && !h.p[1].held && l2(&k) == OFF && r2(&k) == OFF);
    step_rate_focus(1), step(&m), hit_triggers_round(t += 200 * MS);
    CHECK(l2(&k) == OFF && r2(&k) == LOAD);
    m.state[0x1028] = 5, step(&m), hit_triggers_round(t += 2 * MS);   // the point ends
    CHECK(l2(&k) == OFF && r2(&k) == OFF);
    hit_triggers_round(t += 150 * MS);
    // a controller that refuses is asked again, not at every round
    m.state[0x1028] = 4, k.refuse = 1, step(&m), n = k.n;
    hit_triggers_round(t += 200 * MS), hit_triggers_round(t += 2 * MS);
    CHECK_EQ(k.n, n + 1);
    k.refuse = 0;
    step(&m), hit_triggers_round(t += 600 * MS);
    CHECK_EQ(r2(&k), LOAD);
    option("hit-triggers", "0");                  // let go, and RenHDrum's own again
    hit_triggers_round(t += 2 * MS);
    CHECK(r2(&k) == OFF && !k.own);
    hit_triggers_remove(&db), hit_triggers_stop();
    npad_device_remove(&da), npad_device_remove(&db);
    npad_test_reset(), match_events_test_reset();
}

// ---- the controller's speaker: the game's sounds made up, a controller that keeps what it is given
static struct {
    int want, find;                                // the sounds are asked for; how many can be found (their number)
    struct { uint32_t number; uint64_t ns; } q[8];
    int n;
} g_src;
static void src_want(int on) { g_src.want = on; }
static int src_next(uint32_t *number, uint64_t *ns) {
    if (!g_src.n) return 0;
    *number = g_src.q[0].number, *ns = g_src.q[0].ns;
    memmove(g_src.q, g_src.q + 1, sizeof g_src.q[0] * (size_t)--g_src.n);
    return 1;
}
static int16_t g_wave[9601];                       // 200.02 ms at 48 kHz: its last chunk is one frame
static int src_find(uint32_t number, SpeakerSound *out) {   // 1 a hit, 2 a Fever Racket's
    if (!number || (int)number > g_src.find) return 0;
    *out = (SpeakerSound){g_wave, 9601, 48000, number == 2};
    return 1;
}
static void sound(uint32_t number, uint64_t ns) { g_src.q[g_src.n].number = number, g_src.q[g_src.n++].ns = ns; }
typedef struct {
    int calls, refuse, most;
    uint32_t voices;
    const void *pad;
    float first, level[2];                         // of the last sound; of the last one on each controller
    long frames[2];
} Speaker;
static int spk_play(void *ctx, void *pad, uint32_t voice, const float *pcm, int frames, int rate) {
    Speaker *k = ctx;
    if (k->refuse) return 0;
    CHECK(rate == 48000 && frames > 0 && frames <= 240);
    if (voice > k->voices) k->voices = voice, k->first = pcm[0];
    k->calls++, k->pad = pad, k->frames[pad == &g_wave[1]] += frames, k->level[pad == &g_wave[1]] = pcm[0];
    return 1;
}

// Rounds of 4 ms up to `ms` from t: how far ahead of the clock a sound's frames are given.
static uint64_t play_on(Speaker *k, uint64_t t, int ms, int pad) {
    long before = k->frames[pad];
    for (int e = 4; e <= ms; e += 4) {
        pad_speaker_round(t + (uint64_t)e * MS);
        long ahead = k->frames[pad] - before - e * 48;
        if (ahead > k->most) k->most = (int)ahead;
    }
    return t + (uint64_t)ms * MS;
}

static void t_hit_speaker(Cpu *c) {
    (void)c;
    npad_test_reset(), match_events_test_reset();
    static Match m;
    static Pad a, b;
    static PadDevice da, db;
    void *one = &g_wave[0], *two = &g_wave[1];     // what the sink knows them by
    Speaker k = {0};
    for (int i = 0; i < 9601; i++) g_wave[i] = 16384;
    memset(&g_src, 0, sizeof g_src), g_src.find = 2;
    pad_make(&da, &a, "one"), pad_make(&db, &b, "two");
    npad_device_add(&da, NPAD_JOIN_OWN), npad_device_add(&db, NPAD_JOIN_OWN);
    seats();
    match_new(&m);
    pl(&m, 1)[0x478] = 0, pl(&m, 1)[0xB25] = 1;    // two people
    pad_speaker_source(&(SpeakerSource){src_want, src_next, src_find});
    pad_speaker_start(&(SpeakerSink){.ctx = &k, .play = spk_play});
    pad_speaker_add(&da, one), pad_speaker_add(&db, two);
    step(&m);
    pad_speaker_round(plat_now_ns());              // the game's sounds are the default
    CHECK(g_src.want && !k.calls);
    // player 1's hit and the sound that starts with it: whole, on that controller, a little ahead of the clock
    ball_hit(&m, 0, 3, 120), step(&m);
    uint64_t t = plat_now_ns();
    sound(1, t);
    pad_speaker_round(t);
    CHECK(k.voices == 1 && k.pad == one && k.first == 0.5f && k.frames[0] == 1920);
    play_on(&k, t, 240, 0);
    CHECK(k.frames[0] == 9601 && !k.frames[1] && k.most <= 1920);
    // a sound first, its hit read a step later; a sound of nobody's hit: no controller
    k = (Speaker){0};
    sound(1, plat_now_ns());
    pad_speaker_round(plat_now_ns());
    CHECK(!k.calls);
    ball_hit(&m, 1, 3, 120), step(&m);
    t = plat_now_ns();
    pad_speaker_round(t);
    CHECK(k.voices && k.pad == two && !k.frames[0]);
    t = play_on(&k, t, 400, 1);
    CHECK_EQ(k.frames[1], 9601);
    k = (Speaker){0};
    sound(1, t + 200 * MS);
    play_on(&k, t + 200 * MS, 100, 0);
    CHECK(!k.calls);
    // two hits close by: each sound on its own player's (the later hit is nearer to the later sound)
    ball_hit(&m, 0, 3, 120), step(&m);
    t = plat_now_ns(), sound(1, t), pad_speaker_round(t);
    CHECK(k.voices && k.frames[0] == 1920 && !k.frames[1]);
    pad_speaker_round(t + 1000 * MS);              // far behind: it goes on from now, not in one burst
    CHECK(k.frames[0] == 3840);
    play_on(&k, t + 1000 * MS, 400, 0);
    // a Fever Racket's sound: only with a Fever shot
    k = (Speaker){0};
    ball_hit(&m, 0, 3, 120), step(&m), t = plat_now_ns(), sound(2, t);
    play_on(&k, t, 100, 0);
    CHECK(!k.calls);
    put32(m.ball + 0x100, 3), ball_hit(&m, 0, 3, 120), step(&m), t = plat_now_ns(), sound(2, t);
    play_on(&k, t, 300, 0);
    CHECK_EQ(k.frames[0], 9601);
    put32(m.ball + 0x100, -1);
    // every hit: one of nobody's (the computer's) on both, at half
    option("pad-speaker-hits", "all");
    k = (Speaker){0};
    step(&m), t = plat_now_ns() + 1000 * MS, sound(1, t);
    pad_speaker_round(t);
    CHECK(!k.calls);                               // its hit may still come
    pad_speaker_round(t + 40 * MS);
    CHECK(k.frames[0] == 1920 && k.frames[1] == 1920 && k.first == 0.25f);
    // another person's hit: whole on his, at half on the other's (both start afresh: the voices above
    // are ahead of the clock)
    pad_speaker_remove(&da), pad_speaker_remove(&db), pad_speaker_add(&da, one), pad_speaker_add(&db, two);
    k = (Speaker){0};
    ball_hit(&m, 1, 3, 120), step(&m), t = plat_now_ns(), sound(1, t), pad_speaker_round(t);
    CHECK(k.voices && k.level[1] == 0.5f && k.level[0] == 0.25f && k.frames[0] == 1920 && k.frames[1] == 1920);
    option("pad-speaker-hits", "mine");
    pad_speaker_remove(&da), pad_speaker_remove(&db), pad_speaker_add(&da, one), pad_speaker_add(&db, two);
    k = (Speaker){0};
    ball_hit(&m, 1, 3, 120), step(&m), t = plat_now_ns(), sound(1, t), pad_speaker_round(t);
    CHECK(k.frames[1] == 1920 && !k.frames[0]);
    // a player who does not want it; a sound not read yet; a controller that stops taking it
    pad_speaker_round(t + 2000 * MS), pad_speaker_remove(&db), pad_speaker_add(&db, two);
    option("pad-speaker1", "0");
    k = (Speaker){0};
    ball_hit(&m, 0, 3, 120), step(&m), t = plat_now_ns(), sound(1, t), pad_speaker_round(t);
    pad_speaker_remove(&da), pad_speaker_add(&da, one);
    k = (Speaker){0};
    ball_hit(&m, 0, 3, 120), step(&m), t = plat_now_ns(), sound(1, t), pad_speaker_round(t);
    CHECK(!k.calls);
    option("pad-speaker1", "1");
    g_src.find = 0, ball_hit(&m, 0, 3, 120), step(&m), t = plat_now_ns(), sound(1, t), pad_speaker_round(t);
    CHECK(!k.calls);
    g_src.find = 2, k.refuse = 1;
    ball_hit(&m, 0, 3, 120), step(&m), t = plat_now_ns(), sound(1, t), pad_speaker_round(t);
    k.refuse = 0, pad_speaker_round(t + 4 * MS);
    CHECK(!k.calls);
    // off: silent
    option("pad-speaker", "off");
    ball_hit(&m, 0, 3, 120), step(&m), t = plat_now_ns(), sound(1, t), pad_speaker_round(t);
    CHECK(!k.calls && !g_src.want);
    option("pad-speaker", "game");
    pad_speaker_stop();
    npad_device_remove(&da), npad_device_remove(&db);
    npad_test_reset(), match_events_test_reset();
}

const SelfTest st_hits[] = {
    {"input-match-events", NULL, t_match_events},
    {"input-hit-vibration", NULL, t_hit_vibration},
    {"input-hit-triggers", NULL, t_hit_triggers},
    {"input-hit-speaker", NULL, t_hit_speaker},
    {NULL, NULL, NULL},
};
