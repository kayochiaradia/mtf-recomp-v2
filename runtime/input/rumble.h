// Plain rumble: the console's vibration values (two bands per actuator, nn::hid::VibrationValue) played on a
// controller's two rumble motors, the heavy low-frequency one and the light high-frequency one, for every controller
// RenHDrum does not drive. doc: docs/dev/reference/input.md#plain-rumble
//
// The mixer, the curve, the strength and the timing are mkw-recomp's (MIT; THIRD_PARTY_NOTICES.md): a Switch 2 game
// sends HD rumble values in the same small, audio-range amplitudes as this one, which a motor barely turns at when they
// are played linearly. Reorganised here as one state per controller, which its Adapter (pad_gamepad.c) owns.
#pragma once
#include <stdint.h>

#include "pad.h"

// One controller's plain rumble. Values come from hid's IPC threads and rounds run on hid's sampling thread, both
// with npad.c's lock held (pad.h), so the state needs no lock of its own.
typedef struct {
    PadVibration v[2];   // each side's (0 left, 1 right) last value from the game
    uint64_t at[2];      // the sampling time a round first saw it (a side not updated for RUMBLE_STALE_NS is silent)
    uint8_t fresh[2];    // a value came since the last round
    uint8_t seen[2];     // the side has had a value
    uint16_t sent[2];    // the low and high motor values told last
    uint64_t sent_ns;    // when
    uint8_t sent_any;
} Rumble;

// A side that the game has not updated for 250 ms is silent; each send lasts 250 ms and an unchanged value is sent
// again every 50 ms while it is not zero, so the motors stop by themselves when the game stops sending (a pause, a
// freeze, the program ended); a changed value is sent at most every 10 ms (the game streams every few ms). mkw-recomp's
// RUMBLE_STALE_NS, RUMBLE_MS, RUMBLE_REFRESH_NS, RUMBLE_MIN_GAP_NS.
#define RUMBLE_STALE_NS 250000000ull
#define RUMBLE_SEND_MS 250u
#define RUMBLE_REFRESH_NS 50000000ull
#define RUMBLE_MIN_GAP_NS 10000000ull
// The exponent on the amplitude: weak values are lifted (0.1 -> 0.25) where a motor hardly turns (mkw-recomp's
// MKW_RUMBLE_CURVE default, its rumble_motor).
#define RUMBLE_CURVE 0.6f

void rumble_value(Rumble *r, int side, const PadVibration *v);   // a value from the game; side 0 or 1
// The round at sampling time `now`: 1 when the motors must be told *low and *high (0..65535) for *ms milliseconds
// (0 with both motors 0: stop). `quiet`: the motors must be still (RenHDrum plays this controller): a running rumble is
// stopped once, nothing else is sent.
int rumble_round(Rumble *r, uint64_t now, int quiet, uint16_t *low, uint16_t *high, uint32_t *ms);

// The mixer: each side's two bands split by frequency between the heavy and the light motor (rumble_light_share),
// added as energy per motor (the root of the summed squares); the stronger side drives each motor. live[k] 0: side k
// is silent. Each result 0..1.
void rumble_mix(const PadVibration v[2], const int live[2], float *heavy, float *light);
// The share of a band at f Hz that goes to the light motor: none at 160 Hz and below (the low band's neutral
// frequency), all at 320 Hz and above (the high band's), on a log scale between.
float rumble_light_share(float hz);
// A motor's value 0..65535 for a strength 0..1: amplitude^curve x strength, saturating (0 for 0 or NaN).
uint16_t rumble_motor(float amplitude, float curve, float strength);

// The rumble-strength setting (percent, 0..300, default 130: mkw-recomp's MKW_RUMBLE_STRENGTH; with the curve, values
// from 0.66 up reach the motors' full drive; 0 keeps them still): rumble.c's own copy, kept by its applier and read at
// each round. RenHDrum's controllers take the values raw, at its own strength. Called by input_settings.
// doc: docs/dev/reference/settings.md#appliers-and-capabilities
#define RUMBLE_STRENGTH 130
void rumble_settings(void);
int rumble_strength_percent(void);
