// The controllers of a run: the devices the options name, joined to the npads, and the sampling started.
// doc: docs/dev/reference/input.md#devices
#pragma once
#include <stddef.h>
#include <stdio.h>

#include "pad.h"

// The composition root checks the options before anything starts (0: refused, the reason said), calls input_start once,
// after the IPC layer is up and before the game boots, and input_stop at exit (the report of what was sampled;
// vibration stops).
int input_check_options(void);
// Input's part of the settings: the appliers of what applies at once (vibration) with their copies taken, and the
// checks of the players' and the keys' values. Before the settings file is read, and before the self-tests or the
// game (docs/dev/reference/settings.md#appliers-and-capabilities).
void input_settings(void);
void input_start(void);
void input_stop(void);

// --list-controllers (for a launcher): the controllers connected now, one line each, on `out`; no game is needed.
// The exit code (0). doc: docs/dev/reference/input.md#for-a-launcher
int input_list_controllers(FILE *out);

// A player option (player1..player4) as it was understood: automatic (none 0, id ""), no controller (none 1), or the
// controller whose identity is id ("keyboard", "script1".., a gamepad's: input.md#controller-identity). A value that
// is none of these warns and is automatic. 0 when two players name one controller (why says what to do).
#define INPUT_PLAYERS 4

// Session order. The menu gets a copy and must present its generation when moving a device.
// doc: docs/dev/reference/input.md#session-order
typedef struct {
    char name[128];
    int occupied, movable, pressed;
} InputSeat;
typedef struct {
    InputSeat seat[INPUT_PLAYERS];
    uint32_t generation;
} InputSeats;
void input_seats(InputSeats *out);
int input_move(int from, int to, uint32_t generation);   // zero-based, 0 if stale or unavailable

typedef struct {
    int none;
    char id[PAD_ID_MAX];
} InputChoice;
int input_parse_players(const char *const values[INPUT_PLAYERS], InputChoice out[INPUT_PLAYERS], char *why,
                        size_t cap);

// ---- for the on-screen button icons: which controller player 1 holds and how its face buttons map, read-only.
// The side that draws the icons reads it; input knows nothing of fonts or glyphs.
// doc: docs/dev/reference/input.md#for-button-icons
typedef enum { INPUT_FACE_LABEL, INPUT_FACE_POSITION } InputFace;   // the face-buttons option
typedef struct {
    // The controller table's row of npad No1's controller, exactly as the table names it (pad_map.c FAMILIES:
    // "DualSense", "Xbox One / Series", "Joy-Con pair"...; PAD_FAMILY_KEYBOARD; a scripted controller is
    // PAD_FAMILY_SCRIPT). Static storage. NULL: player 1 has no controller.
    const char *family;
    int half;             // 0: the whole controller; 1, 2: the left, right Joy-Con of a pair the game split
    int sideways;         // one Joy-Con held sideways (No1 shows JoyLeft or JoyRight)
    InputFace face;       // the face-buttons option in effect for the run
    uint32_t generation;  // counted up at each change of the fields above
} InputLook;
void input_player1_look(InputLook *out);   // any thread
// fn(ctx) runs after each change of player 1's look (a controller connecting or leaving, the players reassigned, a
// pair split or merged), within 4 ms, on hid's sampling thread and outside input's locks: it reads the look with
// input_player1_look and must not block. Up to 4 observers; 0 when full.
int input_look_observe(void (*fn)(void *ctx), void *ctx);
// How long every controller has been left alone (no button held, no stick tilted past a quarter), in the sampling
// rounds' time; UINT64_MAX when none was used yet. Any thread. doc: docs/dev/reference/window.md#the-pointer
uint64_t input_idle_ns(void);
// Waits up to timeout_ms for a startup icon choice. After the first scans, an idle keyboard feeding player 1
// leaves time for a gamepad to reconnect. A mapped key or a controller taking the slot ends the wait.
int input_wait_start_controllers(unsigned timeout_ms);

// ---- the overlay menu's hold on the controllers (docs/dev/reference/input.md#the-menus-hold): every controller's
// sample of every sampling round (hid's thread, every 4 ms) goes past one filter, which returns 1 to take it from the
// game: the game then reads nothing held and the sticks centred from that controller. The filter runs with input's
// lock held: it must only record what it saw and decide. A scripted controller (a route's) passes too.
// A slot going away also sends a neutral disconnected sample, possibly on the device removal thread.
// Replacing the filter waits for the previous callback to finish.
typedef struct {
    const char *family;   // the controller table's row (PAD_FAMILY_KEYBOARD, PAD_FAMILY_SCRIPT, a gamepad's family)
    int slot;             // which controller (stable while it is connected)
    int connected;
    uint64_t buttons;     // PAD_* bits
    int32_t lx, ly;       // the left stick, up and right positive (-PAD_STICK_MAX..PAD_STICK_MAX)
} InputSample;
typedef int (*InputFilter)(void *ctx, const InputSample *s);
void input_filter_set(InputFilter fn, void *ctx);   // NULL: none

// The keyboard of the game's window as a Pro Controller (pad_keyboard.c); map_spec is the keyboard-map option.
PadDevice *pad_keyboard_new(const char *map_spec);
// The computer's gamepads through SDL3 (pad_sdl.c), on a thread of their own: each a player as it connects. Without
// SDL3 the reason is logged and the game runs with the other controllers. 1 when that thread runs: it settles the
// player options once the gamepads present at the start are found (npad_choices_settle).
int pad_sdl_start(void);
void pad_sdl_stop(void);
// --list-controllers' gamepad lines (input_list_controllers), from the calling thread.
void pad_sdl_list(FILE *out);
