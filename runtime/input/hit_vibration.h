// The runtime's own vibration for a player's hits: the pulse playing on each npad, and how it joins the game's values.
// Off, or with no pulse, the game's values reach the controller bit for bit. The numbers are ours, not the game's.
// doc: docs/dev/reference/input.md#hit-vibration
//
// The pulses belong to npad.c, which calls everything below but the settings under its lock, with its rounds' clock.
#pragma once
#include <stdint.h>

#include "match_events.h"
#include "pad.h"

#define HIT_PLAYERS 4        // the players with options: npads No1 to No4
#define HIT_TAPS 2
typedef struct {
    struct {
        float low, freq_low, high, freq_high;   // how strong each note comes out at its start, 0 to 1 together
        int at_ms, ms;                          // when it starts after the hit, how long it lasts
    } tap[HIT_TAPS];
    int taps;
} HitPulse;

void hit_vibration_settings(void);          // the options' copies and appliers (input_settings)
// How strong a hit is, from 0.12 (a soft lob) to 1 (a Fever Shot, a full charge at speed), whatever the options say.
float hit_vibration_level(const MatchEvent *e);
// The pulse for an event with the options as they are; 0: none (hit-vibration or its player's option off, no strength,
// a charge with the charge's option off).
int hit_vibration_pulse_for(const MatchEvent *e, HitPulse *out);
float hit_vibration_amp(PadVibLaw law, float level);   // the amplitude a controller of that law plays at that strength
// The pulse starts on the npad now, in place of the one playing there; on motors it is longer and never too weak to turn
// them.
void hit_vibration_strike(int npad, const HitPulse *p, PadVibLaw law, uint64_t now_ns);
void hit_vibration_say(const MatchEvent *e, const HitPulse *p, PadVibLaw law);   // its line of the log
int hit_vibration_active(int npad);         // it has a pulse, playing or just run out (hit_vibration_end)
// The pulse's value now: 1 while it lasts (a gap between two taps is neutral), 0 with the neutral value past its end.
int hit_vibration_now(int npad, uint64_t now_ns, PadVibration *out);
void hit_vibration_end(int npad);
// v with the pulse over it: each band is the stronger of the two, with that one's frequency.
void hit_vibration_mix(PadVibration *v, const PadVibration *pulse);
void hit_vibration_report(void);            // the end of the run: how many pulses each player had
void hit_vibration_test_reset(void);
