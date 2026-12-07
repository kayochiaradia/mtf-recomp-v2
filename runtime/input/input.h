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
void input_start(void);
void input_stop(void);

// --list-controllers (for a launcher): the controllers connected now, one line each, on `out`; no game is needed.
// The exit code (0). doc: docs/dev/reference/input.md#for-a-launcher
int input_list_controllers(FILE *out);

// A player option (player1..player4) as it was understood: automatic (none 0, id ""), no controller (none 1), or the
// controller whose identity is id ("keyboard", "script1".., a gamepad's: input.md#controller-identity). A value that
// is none of these warns and is automatic. 0 when two players name one controller (why says what to do).
#define INPUT_PLAYERS 4
typedef struct {
    int none;
    char id[PAD_ID_MAX];
} InputChoice;
int input_parse_players(const char *const values[INPUT_PLAYERS], InputChoice out[INPUT_PLAYERS], char *why,
                        size_t cap);

// The keyboard of the game's window as a Pro Controller (pad_keyboard.c); map_spec is the keyboard-map option.
PadDevice *pad_keyboard_new(const char *map_spec);
// The computer's gamepads through SDL3 (pad_sdl.c), on a thread of their own: each a player as it connects. Without
// SDL3 the reason is logged and the game runs with the other controllers. 1 when that thread runs: it settles the
// player options once the gamepads present at the start are found (npad_choices_settle).
int pad_sdl_start(void);
void pad_sdl_stop(void);
// --list-controllers' gamepad lines (input_list_controllers), from the calling thread.
void pad_sdl_list(FILE *out);
