// What happens in a match, for what the runtime adds to the controllers: a player's own hit, a charge that filled, a
// charge being held. Read from the game's own state at the end of each step of the match; nothing of the game is
// written. doc: docs/dev/reference/input.md#hit-vibration
//
// The generated code calls match_events_step on the game's thread (recomp/versions.py MATCH_STEP_SITES). It takes no
// lock and never waits for a controller: each reader (MatchReader) has a ring of its own, so another one is a
// line in the enum and does not take events from the others.
#pragma once
#include <stdint.h>

typedef enum { MATCH_HIT, MATCH_CHARGE_FULL } MatchEventKind;
typedef struct {
    MatchEventKind kind;
    int player;         // the game's player, 0 to 3
    int npad;           // the npad the game reads that player from (0: No1)
    int shot;           // a hit's type, as the ball keeps it (docs/dev/game/match.md)
    float kmh;          // the ball's speed after the hit, as the game shows it
    int charge;         // the steps the shot was charged for
    int charged;        // it was charged to the full
    int serve_rating;   // a serve's rating, 0 to 2 (the best); 0 for any other hit
    int fever;          // the ball carries a Fever shot
    int buttons;        // what the shot was made with, as MatchHold's
    uint64_t ns;        // plat_now_ns when it was read
} MatchEvent;

// ---- the scan: a pure function over a step's state and the step before's
#define MATCH_PLAYERS 4
#define MATCH_PLAYER_BYTES 0xE30
typedef struct {   // the match's blocks as they are now; one that is NULL is not there (no match)
    const uint8_t *players, *state, *rules, *ball;
    int worth;     // what this step is worth, in 64ths of a game step: 64 at 60 a second (step_rate.h)
} MatchView;
typedef struct {
    int live;           // the step before was one of play: its fields can be compared
    int32_t hits;
    int rating;         // the last serve rating seen that was not 0
    struct { uint8_t swing, full; int charge, charged, buttons, age; } p[MATCH_PLAYERS];
} MatchSnap;
// The events of this step into out, at most cap; prev becomes this step's. why (NULL: not wanted) hears of each edge
// that gave no event, with the reason.
typedef void (*MatchWhy)(void *ctx, const MatchEvent *e, const char *reason);
int match_events_scan(const MatchView *v, MatchSnap *prev, MatchEvent *out, int cap, MatchWhy why, void *ctx);

// The charges held now, by npad.
typedef struct {
    int in_play;        // a rally or a serve is on: 0 between points, in replays, outside a match
    const char *quiet;  // why the match is not to be felt (the game's Vibration is off, online); NULL: it is
    struct {
        int held;           // the player charges a shot
        // The game's buttons it is made with, the console's bits (A 0, B 1, X 2, Y 3, L 6, R 7, ZL 8, ZR 9): a shoulder
        // or a trigger only where the player gave it the lob or the drop shot and holds no face button with it.
        int buttons;
        int charge, full;   // the steps charged; the charge is full
    } p[MATCH_PLAYERS];
} MatchHold;
void match_events_hold_scan(const MatchView *v, MatchHold *out);

// ---- the run
typedef enum { MATCH_READER_VIBRATION, MATCH_READER_TRIGGERS, MATCH_READER_SPEAKER, MATCH_READER_COUNT } MatchReader;
#define MATCH_QUEUE 32
// Generated code, the game's thread: the end of the match's step. The guest addresses of the players, the match's
// state, its rules and the list of balls.
void match_events_step(uint64_t players, uint64_t state, uint64_t rules, uint64_t balls);
// The reader's next event, oldest first; 0 when there is none. One thread at a time for each reader (npad.c's lock for
// the vibration, the gamepads thread for the triggers).
int match_events_next(MatchReader r, MatchEvent *out);
// The charges held at the last step; not in play when the match has not stepped for a while (paused) or while the
// application is out of focus (the settings menu, a library applet). Any thread.
void match_events_hold(MatchHold *out);
// How many sites the generated code has (game_glue()): none for a game version without a row, where nothing here ever
// runs. Set once before the menu starts.
void match_events_set_sites(int n);
int match_events_there(void);
// Whether an online session is active (the composition root gives sdk's answer): no event then, until someone has
// measured whether the game plays a step again online.
void match_events_set_net(int (*active)(void));
// The diagnostic's line for an event a reader has given to a controller, `delay_ns` after it was read.
void match_events_delivered(const MatchEvent *e, uint64_t delay_ns);
void match_events_report(void);           // the end of the run: the counts, the diagnostic's file written out
void match_events_test_reset(void);
