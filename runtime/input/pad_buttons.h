// The player's own layout of a gamepad's buttons (the gamepad-map option): which of the pad's buttons presses each of
// the game's sixteen. Always a swap of the sixteen among themselves, so no button of the game is ever without one.
// Applied to what the game gets, after the menu's hold (npad.c): the menu itself always reads the pad's usual buttons,
// so no layout locks a player out of it. doc: docs/dev/reference/input.md#a-players-own-layout
#pragma once
#include <stddef.h>
#include <stdint.h>

#define PAD_BUTTON_COUNT 16              // targets 0..15 of pad_map.h: the PAD_* bits A .. DOWN
typedef uint64_t PadLayout;              // 4 bits a target, target 0 lowest: the pad's button that presses it
#define PAD_LAYOUT_USUAL 0xFEDCBA9876543210ull

int pad_layout_source(PadLayout l, int target);
// Target's button is `source` from now on; the target that had it takes the one target had.
PadLayout pad_layout_bind(PadLayout l, int target, int source);
// "default", or target=source items joined by ',' ("A=B,B=A", pad_map_target_name's names). 0 with why filled when it
// does not parse or two targets would share a button (out is then the usual layout).
int pad_layout_parse(const char *spec, PadLayout *out, char *why, size_t cap);
void pad_layout_text(PadLayout l, char *out, size_t cap);   // the option's value for l: only what differs
uint64_t pad_layout_apply(PadLayout l, uint64_t buttons);   // the other bits (rail buttons, sticks) as they are

void pad_layout_set(PadLayout l);        // the layout in use, from any thread
PadLayout pad_layout_now(void);
