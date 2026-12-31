// The match's events (see match_events.h). doc: docs/dev/reference/input.md#hit-vibration
//
// The offsets are facts of the 1.1.1 NRO, measured in a match of the owner's (docs/dev/game/match.md): the ball counts
// its hits and names who hit it, so a hit is that count going up by one between two steps of play. The replay after a
// point plays the same state again and counts hits too, hence the guards on the phase and on the replay byte.
#include "match_events.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/draw_skip.h"
#include "base/log.h"
#include "base/step_rate.h"
#include "memory/mem.h"
#include "platform/platform.h"

enum { STATE_REPLAY = 0xFD5, STATE_RATING = 0xFCF, STATE_PHASE = 0x1028, STATE_BYTES = 0x102C, PHASE_PLAY = 4 };
enum { RULES_SHOULDERS = 0x30C, RULES_SLOT = 0x1C, RULES_SLOTS = 4, RULES_OPTIONS = 0x85C, RULES_BYTES = 0x860,
       OPTION_VIBRATION = 1u << 11 };
enum { BALL_SPEED = 0x20, BALL_SHOT = 0xFC, BALL_FEVER = 0x100, BALL_HITTER = 0x118, BALL_HITS = 0x140,
       BALL_BYTES = 0x144 };
enum { P_BUTTONS = 0x90, P_SWING = 0xDC, P_CHARGE = 0xE0, P_FULL = 0xEA, P_COMPUTER = 0x478, P_SLOT = 0xB20,
       P_NPAD = 0xB25 };
enum { SWING_NONE, SWING_CHARGE, SWING_HIT };
enum { SHOULDER_LOB = 6, SHOULDER_DROP = 7 };   // the choices, in the order L, R, ZL, ZR
enum { SHOT_SERVE_FIRST = 0x20, SHOT_SERVE_LAST = 0x22 };
#define BUTTONS_FACE 0xf           // A, B, X and Y in P_BUTTONS
#define BUTTON_L 6                 // the bit of L; R, ZL and ZR are the next
#define PRESS_AGE (20 * 64)        // a shot that starts with nothing held was made with what was let go this recently:
                                   // 20 game steps, in MatchView.worth's 64ths
#define KMH 216.0f                 // the ball's speed, metres a step at 60 a second, as km/h

static int32_t i32(const uint8_t *p) { int32_t v; memcpy(&v, p, sizeof v); return v; }
static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, sizeof v); return v; }
static float f32(const uint8_t *p) { float v; memcpy(&v, p, sizeof v); return v; }
// A float the game counts steps with, as a whole number; one that is no such count is 0.
static int steps(const uint8_t *p) {
    float v = f32(p);
    return v >= 0 && v < 1e6f ? (int)v : 0;
}

static int there(const MatchView *v) { return v->players && v->state && v->rules && v->ball; }
static int in_play(const MatchView *v) {
    return there(v) && v->state[STATE_PHASE] == PHASE_PLAY && !v->state[STATE_REPLAY];
}
static const uint8_t *player(const MatchView *v, int n) { return v->players + (size_t)n * MATCH_PLAYER_BYTES; }
static const char *not_ours(const uint8_t *p) {
    if (p[P_COMPUTER]) return "computer";
    return (int8_t)p[P_NPAD] < 0 ? "no pad" : NULL;
}

static float speed_kmh(const uint8_t *ball) {
    float x = f32(ball + BALL_SPEED), y = f32(ball + BALL_SPEED + 4), z = f32(ball + BALL_SPEED + 8);
    float kmh = sqrtf(x * x + y * y + z * z) * KMH;
    return isfinite(kmh) ? kmh : 0;
}

// The buttons the player holds that make a shot (MatchHold.buttons).
static int shot_buttons(const MatchView *v, const uint8_t *p) {
    uint32_t down = u32(p + P_BUTTONS);
    if (down & BUTTONS_FACE || p[P_SLOT] >= RULES_SLOTS) return (int)(down & BUTTONS_FACE);
    const uint8_t *keys = v->rules + RULES_SHOULDERS + p[P_SLOT] * RULES_SLOT;
    int made = 0;
    for (int k = 0; k < 4; k++)
        if (down >> (BUTTON_L + k) & 1 && (keys[k] == SHOULDER_LOB || keys[k] == SHOULDER_DROP))
            made |= 1 << (BUTTON_L + k);
    return made;
}
// A topspin, a slice or a flat: no shoulder button makes one, whatever was held with it.
static int ground_shot(int shot) { return (shot >= 1 && shot <= 3) || (shot >= 6 && shot <= 0x12); }

static void take_charges(const MatchView *v, MatchSnap *s) {
    for (int n = 0; n < MATCH_PLAYERS; n++) {
        const uint8_t *p = player(v, n);
        uint8_t swing = p[P_SWING];
        int made = shot_buttons(v, p);
        if (made) s->p[n].buttons = made, s->p[n].age = 0;
        else if (swing == SWING_NONE && (s->p[n].age += v->worth) > PRESS_AGE) s->p[n].buttons = 0;
        // The count goes on during the swing and can jump at the contact: the shot's charge is its value as the swing
        // starts. A charge given up starts the next one from nothing.
        if (swing == SWING_HIT && s->p[n].swing != SWING_HIT) {
            int held = s->p[n].swing == SWING_CHARGE;
            s->p[n].charge = held ? steps(p + P_CHARGE) : 0;
            if (!held) s->p[n].charged = 0;
        }
        if (swing == SWING_CHARGE) {
            if (s->p[n].swing != SWING_CHARGE) s->p[n].charged = 0;
            if (p[P_FULL]) s->p[n].charged = 1;
        }
        s->p[n].swing = swing, s->p[n].full = p[P_FULL];
    }
}

static void hit(const MatchView *v, MatchSnap *s, MatchEvent *e) {
    const uint8_t *b = v->ball;
    *e = (MatchEvent){.kind = MATCH_HIT, .player = b[BALL_HITTER], .npad = -1, .shot = i32(b + BALL_SHOT),
                      .kmh = speed_kmh(b), .fever = i32(b + BALL_FEVER) != -1};
    if (e->shot >= SHOT_SERVE_FIRST && e->shot <= SHOT_SERVE_LAST) e->serve_rating = s->rating;
    s->rating = 0;   // the rating is back at 0 on the step the serve counts: it belonged to this hit or to none
    if (e->player >= MATCH_PLAYERS) return;
    e->npad = (int8_t)player(v, e->player)[P_NPAD];
    e->charge = s->p[e->player].charge, e->charged = s->p[e->player].charged;
    e->buttons = s->p[e->player].buttons;
    if (ground_shot(e->shot)) e->buttons &= BUTTONS_FACE;
    s->p[e->player].charge = s->p[e->player].charged = s->p[e->player].buttons = 0;
}

int match_events_scan(const MatchView *v, MatchSnap *prev, MatchEvent *out, int cap, MatchWhy why, void *ctx) {
    MatchSnap was = *prev;
    int n = 0;
    if (!in_play(v)) {
        if (why && there(v) && was.hits != i32(v->ball + BALL_HITS) && i32(v->ball + BALL_HITS) == was.hits + 1) {
            MatchEvent e = {.kind = MATCH_HIT, .player = v->ball[BALL_HITTER], .npad = -1,
                            .shot = i32(v->ball + BALL_SHOT), .kmh = speed_kmh(v->ball)};
            why(ctx, &e, v->state[STATE_REPLAY] ? "replay" : "not in play");
        }
        *prev = (MatchSnap){.hits = there(v) ? i32(v->ball + BALL_HITS) : 0};
        return 0;
    }
    if (v->state[STATE_RATING]) prev->rating = v->state[STATE_RATING];
    if (!was.live) memset(prev->p, 0, sizeof prev->p);
    for (int k = 0; was.live && k < MATCH_PLAYERS; k++) {
        const uint8_t *p = player(v, k);
        if (!p[P_FULL] || was.p[k].full || p[P_SWING] != SWING_CHARGE) continue;
        MatchEvent e = {.kind = MATCH_CHARGE_FULL, .player = k, .npad = (int8_t)p[P_NPAD],
                        .charge = steps(p + P_CHARGE), .charged = 1, .buttons = shot_buttons(v, p)};
        const char *no = not_ours(p);
        if (no) { if (why) why(ctx, &e, no); }
        else if (n < cap) out[n++] = e;
    }
    take_charges(v, prev);
    int32_t hits = i32(v->ball + BALL_HITS);
    if (was.live && hits == was.hits + 1) {
        MatchEvent e;
        hit(v, prev, &e);
        const char *no = e.player >= MATCH_PLAYERS ? "no such player" : not_ours(player(v, e.player));
        if (no) { if (why) why(ctx, &e, no); }
        else if (n < cap) out[n++] = e;
    }
    prev->hits = hits, prev->live = 1;
    return n;
}

void match_events_hold_scan(const MatchView *v, MatchHold *out) {
    *out = (MatchHold){.in_play = in_play(v)};
    if (!out->in_play) return;
    for (int n = 0; n < MATCH_PLAYERS; n++) {
        const uint8_t *p = player(v, n);
        if (not_ours(p) || p[P_SWING] != SWING_CHARGE) continue;
        int i = (int8_t)p[P_NPAD];
        if (i >= MATCH_PLAYERS || out->p[i].held) continue;
        out->p[i].held = 1, out->p[i].buttons = shot_buttons(v, p);
        out->p[i].charge = steps(p + P_CHARGE), out->p[i].full = p[P_FULL] != 0;
    }
}

// ---- the run: the game's thread writes, each reader takes from a ring of its own
typedef struct {
    MatchEvent e[MATCH_QUEUE];
    uint32_t head, tail;    // atomic: written by the game's thread; by the reader
    uint64_t dropped;       // atomic
} Ring;

static struct {
    MatchSnap snap;         // the game's thread only
    Ring ring[MATCH_READER_COUNT];
    uint64_t hold;          // atomic: the charges held, packed (hold_pack)
    uint32_t play;          // atomic: in play, and why the match is quiet << 1
    uint64_t step_ns;       // atomic: when the match last stepped
    uint32_t shoulders[MATCH_PLAYERS];   // the game's thread only: each player's L, R, ZL, ZR choices, as last said
    int said[MATCH_PLAYERS];
    int sites;              // atomic
    int (*net)(void);       // atomic
    uint64_t hits, charges; // atomic: given to the readers
    FILE *log;              // MTF_DIAG_MATCH_EVENTS; stdio locks each line
    int log_asked;          // the game's thread only
} g;

// Two threads share the held charges, so they go over as one word, 16 bits an npad: held, full, the charge (6 bits),
// A B X Y, L R ZL ZR.
enum { HOLD_BITS = 16, CHARGE_MOST = 63 };
#define STALE_NS 250000000ull   // the match has not stepped for this long: it is paused, nothing is held
static const char *const QUIET[] = {NULL, "free: the game's own Vibration option is off", "free: an online match"};
static uint64_t hold_pack(const MatchHold *h) {
    uint64_t w = 0;
    for (int i = 0; i < MATCH_PLAYERS; i++) {
        if (!h->p[i].held) continue;
        uint64_t charge = h->p[i].charge < CHARGE_MOST ? (uint64_t)h->p[i].charge : CHARGE_MOST;
        uint64_t b = (uint64_t)h->p[i].buttons, made = (b & BUTTONS_FACE) | (b >> BUTTON_L & 15) << 4;
        w |= (1 | (uint64_t)h->p[i].full << 1 | charge << 2 | made << 8) << (i * HOLD_BITS);
    }
    return w;
}
void match_events_hold(MatchHold *out) {
    uint64_t w = __atomic_load_n(&g.hold, __ATOMIC_ACQUIRE), at = __atomic_load_n(&g.step_ns, __ATOMIC_ACQUIRE);
    uint32_t play = __atomic_load_n(&g.play, __ATOMIC_ACQUIRE);
    if (plat_now_ns() > at + STALE_NS) w = 0, play = 0;
    *out = (MatchHold){.in_play = (int)(play & 1), .quiet = QUIET[play >> 1]};
    for (int i = 0; i < MATCH_PLAYERS; i++, w >>= HOLD_BITS) {
        out->p[i].held = (int)(w & 1), out->p[i].full = (int)(w >> 1 & 1), out->p[i].charge = (int)(w >> 2 & 63);
        out->p[i].buttons = (int)(w >> 8 & BUTTONS_FACE) | (int)(w >> 12 & 15) << BUTTON_L;
    }
}

// What each player gave L, R, ZL and ZR in the game's options, in the log once and when it changes: whether a trigger
// can charge a shot at all.
static const char *shoulder_name(uint8_t v) {
    return v == 0xff ? "nothing" : v == SHOULDER_LOB ? "lob" : v == SHOULDER_DROP ? "drop shot" : "another action";
}
static void say_shoulders(const MatchView *v) {
    for (int n = 0; in_play(v) && n < MATCH_PLAYERS; n++) {
        const uint8_t *p = player(v, n);
        if (not_ours(p) || p[P_SLOT] >= RULES_SLOTS) continue;
        const uint8_t *k = v->rules + RULES_SHOULDERS + p[P_SLOT] * RULES_SLOT;
        if (g.said[n] && g.shoulders[n] == u32(k)) continue;
        g.said[n] = 1, g.shoulders[n] = u32(k);
        rt_log("input: the game's player %d (npad %d) has L: %s, R: %s, ZL: %s, ZR: %s", n + 1, (int8_t)p[P_NPAD] + 1,
               shoulder_name(k[0]), shoulder_name(k[1]), shoulder_name(k[2]), shoulder_name(k[3]));
    }
}

static void log_open_once(void) {
    if (g.log_asked) return;
    g.log_asked = 1;
    const char *path = getenv("MTF_DIAG_MATCH_EVENTS");
    if (!path || !*path) return;
    FILE *f = fopen(path, "w");
    if (!f) {
        rt_say("input: cannot write the match events %s; the run goes on without them", path);
        return;
    }
    setvbuf(f, NULL, _IOFBF, 1 << 16);
    fprintf(f, "# step\tms\tevent\tplayer\tnpad\tshot\tkm/h\tcharge\tfull\trating\tfever\toutcome\n");
    __atomic_store_n(&g.log, f, __ATOMIC_RELEASE);
}

static void log_line(const MatchEvent *e, const char *outcome) {
    FILE *f = __atomic_load_n(&g.log, __ATOMIC_ACQUIRE);
    if (f) fprintf(f, "%llu\t%.2f\t%s\t%d\t%d\t%#x\t%.1f\t%d\t%d\t%d\t%d\t%s\n", (unsigned long long)draw_skip_step(),
                   (double)plat_now_ns() / 1e6, e->kind == MATCH_HIT ? "hit" : "charge", e->player, e->npad, (unsigned)e->shot, (double)e->kmh,
                   e->charge, e->charged, e->serve_rating, e->fever, outcome);
}
static void log_why(void *ctx, const MatchEvent *e, const char *reason) { (void)ctx, log_line(e, reason); }

void match_events_delivered(const MatchEvent *e, uint64_t delay_ns) {
    char text[48];
    if (!__atomic_load_n(&g.log, __ATOMIC_ACQUIRE)) return;
    snprintf(text, sizeof text, "delivered after %.2f ms", (double)delay_ns / 1e6);
    log_line(e, text);
}

static void push(const MatchEvent *e) {
    for (int r = 0; r < MATCH_READER_COUNT; r++) {
        Ring *q = &g.ring[r];
        uint32_t head = __atomic_load_n(&q->head, __ATOMIC_RELAXED);
        if (head - __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE) == MATCH_QUEUE) {   // the newest is the one let go
            __atomic_fetch_add(&q->dropped, 1, __ATOMIC_RELAXED);
            continue;
        }
        q->e[head % MATCH_QUEUE] = *e;
        __atomic_store_n(&q->head, head + 1, __ATOMIC_RELEASE);
    }
}

int match_events_next(MatchReader r, MatchEvent *out) {
    Ring *q = &g.ring[r];
    uint32_t tail = __atomic_load_n(&q->tail, __ATOMIC_RELAXED);
    if (tail == __atomic_load_n(&q->head, __ATOMIC_ACQUIRE)) return 0;
    *out = q->e[tail % MATCH_QUEUE];
    __atomic_store_n(&q->tail, tail + 1, __ATOMIC_RELEASE);
    return 1;
}

static const uint8_t *block(uint64_t a, uint64_t n) {
    return a && mem_guest_ok(a, n, 0) ? (const uint8_t *)(uintptr_t)a : NULL;
}
// The first ball of the game's list: the list's word points at the entries, whose first is the ball.
static const uint8_t *first_ball(uint64_t balls) {
    uint64_t a = balls;
    for (int k = 0; k < 2; k++) {
        const uint8_t *p = block(a, sizeof a);
        if (!p) return NULL;
        memcpy(&a, p, sizeof a);
    }
    return block(a, BALL_BYTES);
}

void match_events_step(uint64_t players, uint64_t state, uint64_t rules, uint64_t balls) {
    log_open_once();
    MatchView v = {block(players, (uint64_t)MATCH_PLAYERS * MATCH_PLAYER_BYTES), block(state, STATE_BYTES),
                   block(rules, RULES_BYTES), first_ball(balls), step_rate_worth()};
    MatchEvent e[MATCH_PLAYERS + 1];
    int n = match_events_scan(&v, &g.snap, e, MATCH_PLAYERS + 1, g.log ? log_why : NULL, NULL);
    int (*net)(void) = __atomic_load_n(&g.net, __ATOMIC_ACQUIRE);
    int off = v.rules && !(u32(v.rules + RULES_OPTIONS) & OPTION_VIBRATION);
    const char *quiet = off ? "the game's Vibration is off" : net && net() ? "online" : NULL;
    MatchHold hold = {0};
    // Behind the settings menu the match still steps, and stands still with a charge half made: nothing is held then.
    // (A window without the focus needs nothing: its controllers read as let go.)
    if (!quiet && step_rate_in_focus()) match_events_hold_scan(&v, &hold);
    __atomic_store_n(&g.hold, hold_pack(&hold), __ATOMIC_RELEASE);
    __atomic_store_n(&g.play, (uint32_t)(hold.in_play | (!quiet ? 0 : off ? 1 : 2) << 1), __ATOMIC_RELEASE);
    __atomic_store_n(&g.step_ns, plat_now_ns(), __ATOMIC_RELEASE);
    say_shoulders(&v);
    for (int k = 0; k < n; k++) {
        e[k].ns = plat_now_ns();
        log_line(&e[k], quiet ? quiet : "given");
        if (quiet) continue;
        __atomic_fetch_add(e[k].kind == MATCH_HIT ? &g.hits : &g.charges, 1, __ATOMIC_RELAXED);
        push(&e[k]);
    }
}

void match_events_set_sites(int n) { __atomic_store_n(&g.sites, n, __ATOMIC_RELEASE); }
int match_events_there(void) { return __atomic_load_n(&g.sites, __ATOMIC_ACQUIRE) > 0; }
void match_events_set_net(int (*active)(void)) { __atomic_store_n(&g.net, active, __ATOMIC_RELEASE); }

void match_events_report(void) {
    uint64_t hits = __atomic_load_n(&g.hits, __ATOMIC_RELAXED), charges = __atomic_load_n(&g.charges, __ATOMIC_RELAXED);
    uint64_t lost = __atomic_load_n(&g.ring[MATCH_READER_VIBRATION].dropped, __ATOMIC_RELAXED);
    if (hits || charges)
        rt_log("input: match events: %llu hits of the players, %llu full charges, %llu lost to a full queue",
               (unsigned long long)hits, (unsigned long long)charges, (unsigned long long)lost);
    FILE *f = __atomic_load_n(&g.log, __ATOMIC_ACQUIRE);
    if (f) fflush(f);
}

void match_events_test_reset(void) {
    FILE *f = g.log;
    int asked = g.log_asked;
    memset(&g, 0, sizeof g);
    g.log = f, g.log_asked = asked;
}
