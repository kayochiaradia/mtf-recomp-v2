// HD rumble's routing: which players' controllers RenHDrum plays. doc: docs/dev/reference/input.md#hd-rumble
//
// Every player's controller whose family has an engine (the controller table's hd_rumble) is given to RenHDrum's
// bridge, and each plays its own player's values: rh_vibration_for (0.8.1 and later) takes the controller they are for.
// A controller plays through RenHDrum or on its motors (rumble.c), never both and never neither: the device is switched
// (pad_gamepad_set_hd) as the bridge says it plays it or not, asked again twice a second, since a DualSense's engine
// can start late (its audio output opens after the controller) or stop (its Bluetooth link failed). The bridge has a
// single engine for each family but the DualSense's: of two such controllers the lower-numbered player's gets it. When
// the players change (one joins or leaves, the game swaps or splits them) the engines follow.
//
// The bridge is behind HdBridge (RenHDrum's in pad_sdl.c, a fake in the self-tests). Every call here but the reads is
// made on the bridge's thread: pad_sdl.c's gamepads thread, since the bridge calls SDL.
#pragma once

#include "pad.h"

typedef struct {
    void *ctx;
    int (*attach)(void *ctx, void *pad);    // the bridge takes the pad; 1 when it plays it now
    void (*detach)(void *ctx, void *pad);   // the bridge lets it go (its neutral packet: the controller is still)
    void (*enable)(void *ctx, int on);      // the bridge's own master switch (rh_set_enabled)
    int (*active)(void *ctx, void *pad);    // the bridge plays the pad now (rh_is_active); NULL: as attach said
} HdBridge;

// The switches, live (RenHDrum 0.7.2's checklist, item 3, and its "Runtime toggle"): HD rumble plays only while both
// `vibration` and `hd-rumble` are on. pad_hd.c keeps its own copy of the two, by appliers registered here (called by
// input_settings); the bridge's thread turns the bridge off (the controllers let go first) or on (they are taken
// again) at its next round. doc: docs/dev/reference/settings.md#appliers-and-capabilities
void pad_hd_settings(void);
int pad_hd_on(void);                        // both switches are on now; any thread

void pad_hd_start(const HdBridge *b);       // the bridge is up (copied); its master switch already set to pad_hd_on()
// A controller whose family has an engine opened (its device's vibration kind is PAD_VIB_HD); `pad` is what the bridge
// knows it by (SDL's gamepad). After npad_device_add.
void pad_hd_add(PadDevice *d, void *pad);
void pad_hd_remove(PadDevice *d);           // it goes away: after npad_device_remove, before its pad is closed
void pad_hd_update(uint64_t now_ns);        // each round of the bridge's thread: follows the players (one atomic read)
void pad_hd_stop(void);                     // the bridge goes away: the controllers it plays are let go, none after
// One of RenHDrum's own options changed (its page): the next update asks the bridge at once whether it still plays each
// controller (the DualSense's Standard rumble type takes it off RenHDrum's engines), and offers again those it refused.
// The bridge's thread.
void pad_hd_recheck(void);
// The bridge did not take a value for a controller it was playing (rh_vibration_for's 0: its engine stopped by itself):
// the next update asks what it still plays instead of waiting for the half second. Any thread; takes no lock.
void pad_hd_dropped(void);
const PadDevice *pad_hd_driven(void);       // of those RenHDrum plays, the lowest-numbered player's; NULL: none. Any thread
