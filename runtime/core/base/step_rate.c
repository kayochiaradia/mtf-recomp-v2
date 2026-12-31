// The step rate: steps a second in a match and the game time each one is worth.
// doc: docs/dev/reference/frame-pipeline.md#step-rate
//
// What the game does (read in its code): its match advances each step by its game-speed float,
// speed byte / 64 of a 1/60 s step (the byte is 64, lower in its own slow motion). The ball turns the float into
// whole 64ths and sub-steps past 64 (NRO+0x1081B40: at most to the next 64th boundary a pass, phase kept in its +0x40);
// the players turn it into whole 64ths too (NRO+0x1063078). What we do: at N steps a second each step is worth 60/N of
// a game step, so the runtime multiplies the stored float by that (recomp/versions.py STEP_SCALE_SITES) and the game's
// own slow motion composes with it. When 3840/N 64ths is not whole (90: 42.67) the steps take its two neighbours in
// turn so that a second sums to exactly 3840, as the game truncates to whole 64ths and a constant 42 would run the
// match 1.6 % slow.
//
// Only the match runs at N (packet G, frame-pipeline.md#the-match-signal): a step is in the match when the game stored
// its game-speed float since the step before's decision (the match step stores it once a step, NRO+0x1018B20); every
// other step (menus, title, movies, loads, results, and whatever of the match does not run its simulation) is the
// game's own 1/60 s step, as Longshot keeps its title and movies at 60. What still counts steps inside the match is
// gated on rt_step_tick: the game steps that begin in the current step (its game time [acc, acc + worth) in 64ths holds
// a multiple of 64), 1 in every step at 60, 0 or 1 above it (recomp/versions.py STEP_TICK_SITES, STEP_TICK_BYPASSES).
#include "step_rate.h"

#include <math.h>
#include <string.h>

#include "base/log.h"

int rt_step_tick = 1;                      // atomic: the game steps the current step begins
static int g_target = STEP_RATE_NOMINAL;   // atomic: the rate a match runs at
static int g_rate = STEP_RATE_NOMINAL;     // atomic: the current step's rate
static int g_worth = 64;                   // atomic: the current step's worth in 64ths
static int g_stores;                       // atomic: game-speed stores since the last decision
static int g_focus = 1;                    // atomic: the application in focus (step_rate_focus)
static int g_match;                        // atomic: the current step is in the match
static uint32_t g_k;                       // the main thread: the step's index in the second under way at g_rate
// the main thread: game time at the step's start, mod 64 (64ths); kept across a change of rate, so game time goes on
// without a jump (a second sums to exactly 3840 from the change on: g_k starts again there)
static uint32_t g_acc;
static uint32_t g_step_lag;   // the main thread: the current step's own 64 - worth
static int64_t g_lag;         // atomic: 64ths of a game step the steps before the current one were worth less than 64
// A step's decision: its rate, its index in the second, the game time at its start (mod 64)
typedef struct {
    uint16_t rate, k;
    uint8_t acc;
} step_t;
#define STEP_KEPT 4096         // the steps the game keeps its players' input of, numbered 0 to 4095
static step_t g_now;                // the main thread: the current step's
static step_t g_kept[STEP_KEPT];    // the main thread: each kept step's, by its number (rate 0: none)
static int g_next = -1;             // the main thread: the number of a replay's next step, until it has run; or -1
static int g_restored;              // the main thread: a kept state came back; its own store of the float is still to come
static int g_from = -1;             // the main thread: the number the current decision was kept under, or -1
static int g_ordinary = 1;          // atomic: the match is one whose steps may be parts of a game step
static uint32_t g_speed, g_speed_part;   // the main thread: the game-speed float last stored: the game's, as scaled
static _Thread_local int t_whole;   // inside a call that runs whole (step_rate_whole_begin): 1, 2 the float restored
static _Thread_local uint32_t t_speed;   // the float it began with
static uint64_t g_steps_at[2], g_switches;   // steps at 60 and above it, rate switches (the run's log)

// doc: docs/dev/reference/frame-pipeline.md#step-rate
int step_rate_advance(int rate, uint32_t k) {
    if (rate <= 0) return 64;
    uint64_t r = (uint64_t)rate, i = k % r;
    return (int)((i + 1) * STEP_RATE_UNITS / r - i * STEP_RATE_UNITS / r);
}

// doc: docs/dev/reference/frame-pipeline.md#step-rate
int step_rate_ticks(uint32_t acc, int worth) {
    if (worth <= 0) return 0;
    return (int)((acc + (uint32_t)worth + 63) / 64 - (acc + 63) / 64);
}

int step_rate_set(int rate) {
    // below 60 a step would begin two game steps, which a step counter's #1 or #0 cannot count (rt_step_tick 2)
    if (rate < STEP_RATE_NOMINAL || rate > STEP_RATE_UNITS) return 0;
    __atomic_store_n(&g_target, rate, __ATOMIC_RELEASE);
    return 1;
}

// The current step is step k of a second at `rate`, and starts acc 64ths into a game step.
static void decide(int rate, uint32_t k, uint32_t acc) {
    int worth = step_rate_advance(rate, k);
    g_now = (step_t){(uint16_t)rate, (uint16_t)k, (uint8_t)acc};
    g_k = (k + 1) % (uint32_t)rate;
    g_acc = (acc + (uint32_t)worth) & 63;
    g_step_lag = (uint32_t)(64 - worth);
    __atomic_store_n(&g_rate, rate, __ATOMIC_RELEASE);
    __atomic_store_n(&rt_step_tick, step_rate_ticks(acc, worth), __ATOMIC_RELEASE);
    __atomic_store_n(&g_worth, worth, __ATOMIC_RELEASE);
}

// doc: docs/dev/reference/frame-pipeline.md#the-match-signal
void step_rate_step(void) {
    // Out of focus the game still runs its match step (it stores the float behind the settings menu, run vb2) but its
    // match stands still: 60, as its own pause.
    int match = __atomic_exchange_n(&g_stores, 0, __ATOMIC_ACQ_REL) > 0 && __atomic_load_n(&g_focus, __ATOMIC_ACQUIRE);
    int part = match && __atomic_load_n(&g_ordinary, __ATOMIC_ACQUIRE);
    int rate = part ? __atomic_load_n(&g_target, __ATOMIC_ACQUIRE) : STEP_RATE_NOMINAL;
    if (match && g_from >= 0 && g_from == g_next) g_next = -1;   // it had its decision and the game did not number it
    step_t kept = part && g_next >= 0 ? g_kept[g_next] : (step_t){0};   // a replay runs the steps as they were
    g_from = kept.rate ? g_next : -1;
    if (kept.rate) rate = kept.rate;
    int was = __atomic_load_n(&g_rate, __ATOMIC_RELAXED);
    if (rate != was) {   // a new rate starts its own second; the running sum g_acc goes on
        if (++g_switches <= 16 || !(g_switches & 1023))
            rt_log("step-rate: %d steps a second (%s; switch %llu)", rate,
                   match ? "the match runs its simulation" : "outside the match's simulation",
                   (unsigned long long)g_switches);
        g_k = 0;
    }
    __atomic_add_fetch(&g_lag, g_step_lag, __ATOMIC_RELEASE);
    if (kept.rate) decide(rate, kept.k, kept.acc);
    else decide(rate, g_k, g_acc);
    __atomic_store_n(&g_match, match, __ATOMIC_RELEASE);
    g_steps_at[rate != STEP_RATE_NOMINAL]++;
}

void step_rate_focus(int in_focus) { __atomic_store_n(&g_focus, in_focus != 0, __ATOMIC_RELEASE); }
int step_rate_in_focus(void) { return __atomic_load_n(&g_focus, __ATOMIC_ACQUIRE); }

int step_rate_now(void) { return __atomic_load_n(&g_rate, __ATOMIC_ACQUIRE); }
int step_rate_worth(void) { return t_whole ? 64 : __atomic_load_n(&g_worth, __ATOMIC_ACQUIRE); }
int step_rate_in_match(void) { return __atomic_load_n(&g_match, __ATOMIC_ACQUIRE); }
int step_rate_tick(void) { return __atomic_load_n(&rt_step_tick, __ATOMIC_ACQUIRE); }

// Rounded to the nearest ns: at 60 the 16666667 of the 60 Hz pacing (NVN_PERIOD_NS) as before, not 16666666.
uint64_t step_rate_period_ns(void) {
    uint64_t r = (uint64_t)step_rate_now();
    return (1000000000ull + r / 2) / r;
}

// doc: docs/dev/reference/frame-pipeline.md#step-rate
uint32_t step_rate_scale_bits(uint32_t bits) {
    if (g_restored) g_restored = 0;   // the store of the state that came back, not of a step
    else __atomic_add_fetch(&g_stores, 1, __ATOMIC_RELEASE);   // the match signal: its simulation ran in this step
    g_speed = bits;
    return g_speed_part = step_rate_seconds_bits(bits);
}

// The rest of the current step runs as the step with this number did; 0: that is not known.
static int decide_as(int number) {
    step_t kept = g_kept[number];
    if (!kept.rate || !__atomic_load_n(&g_ordinary, __ATOMIC_ACQUIRE)) return 0;
    decide(kept.rate, kept.k, kept.acc);
    g_from = number;
    return 1;
}

// doc: docs/dev/reference/frame-pipeline.md#ordinary-matches
void step_rate_kind(uint64_t adventure, uint64_t special, uint32_t kind, uint32_t mode, uint32_t flags,
                    uint32_t replay) {
    if (!(replay & 0xff)) g_next = -1;
    // the modes of a match without rules of its own: none set, 0-3 and 0xB. Swing (0xF, 0x10) stays at 60: the game
    // reads a swing from the controller's last three directions, kept one a step (NRO+0x111A440)
    int m = (int32_t)mode, plain = m >= -1 && (m <= 3 || m == 0xb);
    int ordinary = !adventure && !special && kind == 0x14 && plain && !(flags & 0x8000);
    if (__atomic_exchange_n(&g_ordinary, ordinary, __ATOMIC_ACQ_REL) != ordinary)
        rt_log("step-rate: %s match (kind %#x, mode %#x, flags %#x%s%s): %s", ordinary ? "an ordinary" : "a special",
               kind, mode, flags, adventure ? ", adventure" : "", special ? ", its own object" : "",
               ordinary ? "its steps at the set rate" : "its steps stay at 60");
}

// doc: docs/dev/reference/frame-pipeline.md#replays
uint32_t step_rate_record(uint32_t number, uint32_t replay) {
    if (replay & 0xff) g_next = (int)((number + 1) % STEP_KEPT);
    else {
        g_next = -1;
        g_kept[number % STEP_KEPT] = g_now;
        g_kept[(number + 1) % STEP_KEPT].rate = 0;   // what is kept there is another point's
    }
    return number;
}

// doc: docs/dev/reference/frame-pipeline.md#replays
// The game goes back within a step and runs step number + 1 in the rest of it.
uint32_t step_rate_replay(uint32_t number) {
    g_next = (int)((number + 1) % STEP_KEPT);
    g_restored = 1;
    decide_as(g_next);
    return number;
}

// doc: docs/dev/reference/frame-pipeline.md#replays
uint32_t step_rate_again(uint32_t same) {
    if (g_next < 0 || !decide_as(g_next)) decide(step_rate_now(), g_k, g_acc);
    return same;
}

// doc: docs/dev/reference/frame-pipeline.md#replays
uint32_t step_rate_begin(uint32_t same) {
    if (g_next >= 0 && g_from != g_next) decide_as(g_next);   // the first step after a pause was decided at 60
    return same;
}

// doc: docs/dev/reference/frame-pipeline.md#whole-steps
int step_rate_whole_begin(uint32_t *speed) {
    if (step_rate_worth() == 64) return 0;
    if (!step_rate_tick()) return 1;
    t_speed = *speed;
    t_whole = t_speed == g_speed_part ? 2 : 1;
    if (t_whole == 2) *speed = g_speed;
    return 0;
}

// doc: docs/dev/reference/frame-pipeline.md#whole-steps
void step_rate_whole_end(uint32_t *speed) {
    int was = t_whole;
    if (!was) return;
    t_whole = 0;
    if (was == 2 && *speed == g_speed) *speed = g_speed_part = step_rate_seconds_bits(g_speed);
    else if (*speed != t_speed) g_speed = *speed, *speed = g_speed_part = step_rate_seconds_bits(g_speed);
}

// doc: docs/dev/reference/frame-pipeline.md#step-counters
uint32_t step_rate_seconds_bits(uint32_t bits) {
    int worth = step_rate_worth();
    if (worth == 64) return bits;   // the game's own value, bit for bit
    float f;
    memcpy(&f, &bits, 4);
    f *= (float)worth / 64.0f;      // worth / 64 is exact in a float; byte/64 x worth/64 is a whole 4096th
    memcpy(&bits, &f, 4);
    return bits;
}

// doc: docs/dev/reference/frame-pipeline.md#step-counters
uint32_t step_rate_frame_bits(uint32_t bits) {
    int64_t lag = __atomic_load_n(&g_lag, __ATOMIC_ACQUIRE);
    if (!lag) return bits;   // no step above 60 yet: the game's own value
    float f;
    memcpy(&f, &bits, 4);
    f = (float)((double)f - (double)lag / 64.0);
    memcpy(&bits, &f, 4);
    return bits;
}

static double part_float(uint32_t bits) {
    float f;
    memcpy(&f, &bits, 4);
    return (double)f;
}

static uint32_t part_bits(double v) {
    float f = (float)v;
    uint32_t bits;
    memcpy(&bits, &f, 4);
    return bits;
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
// x += k (target - x) once a game step leaves (1 - k) of the way; w of a step leaves (1 - k)^w of it.
uint32_t step_rate_ease_bits(uint32_t k) {
    int worth = step_rate_worth();
    double f = part_float(k);
    return worth == 64 || !(f > 0 && f < 1) ? k : part_bits(1 - pow(1 - f, worth / 64.0));
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_keep_bits(uint32_t k) {
    int worth = step_rate_worth();
    double f = part_float(k);
    return worth == 64 || !(f > 0 && f < 1) ? k : part_bits(pow(f, worth / 64.0));
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_per_bits(uint32_t bits) {
    int worth = step_rate_worth();
    return worth == 64 ? bits : part_bits(part_float(bits) * 64.0 / worth);
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
// x = 0.9 x + add: the add that belongs to a keep of 0.9^w, so that x still settles at add / 0.1.
uint32_t step_rate_push_bits(uint32_t add) {
    int worth = step_rate_worth();
    return worth == 64 ? add : part_bits(part_float(add) * (1 - pow(0.9, worth / 64.0)) / 0.1);
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
// The game keeps int(old + speed). A part of a step would never reach the next whole number, so the whole speed is
// given on the steps that begin a game step, and on the first one: the game looks for a count of 1 after it.
uint32_t step_rate_count_bits(uint32_t sum, uint32_t old) {
    int worth = step_rate_worth();
    if (worth == 64) return sum;
    double n = part_float(old), speed = part_float(sum) - n;
    return part_bits(step_rate_tick() || n == 0 ? n + speed * 64.0 / worth : n);
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
// "Is the game slower than normal" is asked of the game's own speed, not of the part of a step the runtime stored.
uint32_t step_rate_own_bits(uint32_t speed) { return speed == g_speed_part ? g_speed : speed; }

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_moved_bits(uint32_t sum, uint32_t added, uint32_t old) {
    int worth = step_rate_worth();
    return worth == 64 ? sum : part_bits(part_float(old) + part_float(added) * worth / 64.0);
}

// doc: docs/dev/reference/audio.md#sounds-by-the-step
int rt_sound_tick = 1;                   // atomic: the counts of the pass of the sound under way move
static _Thread_local int t_sound_sent;   // the pass that begins next in this thread is a step's
void step_rate_sound_sent(void) { t_sound_sent = 1; }
void step_rate_sound_begin(void) {
    __atomic_store_n(&rt_sound_tick, !t_sound_sent || step_rate_tick(), __ATOMIC_RELEASE);
    t_sound_sent = 0;
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_chance(uint32_t draw) { return step_rate_tick() ? draw : 99; }

// The ball (NRO+0x1081B40) cuts its steps at the ends of the game steps: phase is where in the game step a pass begins,
// used what it takes, in 64ths; phase + used == 64 is a pass that ends one, where the game applies its whole-step
// physics. A step of 64 has no other passes but after a contact.
static int ball_ends(uint32_t phase, uint32_t used) { return (int8_t)phase + (int)(used & 0xff) == 64; }

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
// After a contact the ball waits for the end of the game step: 64 - phase. A contact exactly at the end has nothing to
// wait for; the game says 0 only when the pass took all 64.
uint32_t step_rate_ball_wait(uint32_t wait, uint32_t used) {
    return step_rate_worth() != 64 && wait == 64 && (used & 0xff) ? 0 : wait;
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
// The next steps pay the wait back (the phase kept is -wait). What is left of this step is dropped as well: it is part
// of the wait, not beside it.
uint32_t step_rate_ball_owed(uint32_t minus_wait, uint32_t left) {
    if (step_rate_worth() == 64) return minus_wait;
    int wait = -(int32_t)minus_wait - (int32_t)left;
    return (uint32_t)(wait > 0 ? -wait : 0);
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_ball_used(uint32_t used) { return step_rate_worth() == 64 || !used ? used : 64; }

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_ball_moved(uint32_t distance, uint32_t used) {
    used &= 0xff;
    return step_rate_worth() == 64 || !used || used == 64 ? distance : part_bits(part_float(distance) * 64.0 / used);
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_ball_still(uint32_t count, uint32_t phase, uint32_t used) {
    return step_rate_worth() == 64 || ball_ends(phase, used) ? count : count - 1;
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
int step_rate_ball_holds(uint32_t count, uint32_t phase, uint32_t used) {
    return step_rate_worth() != 64 && (int8_t)count >= 1 && !ball_ends(phase, used);
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
// The racket meets the ball on one frame of the stroke, a whole number the game's steps land on; its aim, the pose and
// two of its tests ask for that frame itself. Parts of a step that do not add up to it (165: 0.36) went past it.
uint32_t step_rate_swing(uint32_t sum, uint32_t old, uint32_t contact) {
    if (step_rate_worth() == 64) return sum;
    double at = (double)(int32_t)contact;
    return part_float(old) < at && part_float(sum) > at ? part_bits(at) : sum;
}

// The server's walk: a game step makes the speed WALK_KEEP x itself + a push from the stick, then moves the place by it.
// For w of a game step both follow the same curve through the game's own points: with the speed the push settles at,
// rest = push / (1 - keep), the speed is rest + (old - rest) x keep^w, and the place moves by the sum of the speeds so
// far. Parts that add up to a game step give what the game's step gives, whatever the parts.
#define WALK_KEEP 0.7

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_walk_speed(uint32_t old, uint32_t game) {
    int worth = step_rate_worth();
    if (worth == 64) return game;
    double v = part_float(old), rest = (part_float(game) - WALK_KEEP * v) / (1 - WALK_KEEP);
    return part_bits(rest + (v - rest) * pow(WALK_KEEP, worth / 64.0));
}

// How far the place moves in the step that took the speed from old to now.
static double walk_move(double old, double now, int worth) {
    double w = worth / 64.0, kept = pow(WALK_KEEP, w);
    return (now - old * kept) / (1 - kept) * w + (old - now) * WALK_KEEP / (1 - WALK_KEEP);
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_walk_place(uint32_t game, uint32_t place, uint32_t old, uint32_t speed) {
    int worth = step_rate_worth();
    if (worth == 64) return game;
    return part_bits(part_float(place) + walk_move(part_float(old), part_float(speed), worth));
}

// doc: docs/dev/reference/frame-pipeline.md#movements-by-the-step
uint32_t step_rate_walk_cut(uint32_t cut, uint32_t old, uint32_t speed) {
    int worth = step_rate_worth();
    double now = part_float(speed), move = worth == 64 ? now : walk_move(part_float(old), now, worth);
    // in the game's step the move is the speed itself: the same part of the speed goes as of the move
    return move == now || fabs(move) < 1e-9 ? cut : part_bits(part_float(cut) * now / move);
}

void step_rate_finish(void) {
    if (g_steps_at[1] || g_switches)
        rt_log("step-rate: %llu steps at 60 a second, %llu above it (the match), %llu switches",
               (unsigned long long)g_steps_at[0], (unsigned long long)g_steps_at[1], (unsigned long long)g_switches);
}
