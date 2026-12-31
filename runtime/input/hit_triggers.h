// A DualSense's triggers in a match: L2 or R2 gets harder while the player charges a shot with it, and shakes at the
// hit that shot becomes. A trigger the shot was not made with stays still, and a shot by any other button moves neither:
// while the option is on RenHDrum's own trigger effects (HD Haptics+), which follow every vibration, stand back too.
// Every player's own DualSense, by cable or Bluetooth, sent through SDL; it needs no RenHDrum. Off by default.
// doc: docs/dev/reference/input.md#charging-on-the-triggers
#pragma once
#include <stdint.h>

#include "pad.h"

#define TRIGGER_REPORT 47   // DS5EffectsState_t, what SDL_SendGamepadEffect takes for a DualSense
typedef struct {
    void *ctx;
    int (*send)(void *ctx, void *pad, const uint8_t report[TRIGGER_REPORT]);   // 1: the controller's driver took it
    void (*own)(void *ctx, int on);   // 1: nobody else is to drive the triggers; 0: ours are let go. NULL: nobody else
} TriggerSink;

void hit_triggers_settings(void);   // the option's copy and applier (input_settings)
// The rest on the gamepads thread, whose the controllers are.
void hit_triggers_start(const TriggerSink *s);        // copied
void hit_triggers_add(PadDevice *d, void *pad);       // a DualSense opened; pad: what the sink knows it by
void hit_triggers_remove(PadDevice *d);               // it goes away: before its pad is closed
void hit_triggers_round(uint64_t now_ns);             // each round
void hit_triggers_stop(void);                         // the end of the run: every trigger free, the counts in the log
