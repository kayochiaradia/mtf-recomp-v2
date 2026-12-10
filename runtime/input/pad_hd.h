// HD rumble's routing: the one controller RenHDrum plays, player 1's. doc: docs/dev/reference/input.md#hd-rumble
//
// RenHDrum's bridge plays every vibration value it is given on every controller it drives: it knows no players. So it
// drives one controller, the one on npad No1 when that controller's family has an engine (the controller table's
// hd_rumble), and every other controller plays its own values on its motors (rumble.c). When player 1's controller
// changes (another takes No1, it goes away, the game swaps or splits the players) the bridge lets the old one go and
// takes the new one. dkb-pc-recomp and mkw-recomp do the same (RenHDrum 0.7.2 docs/integration/recomp-games.md,
// section 11, lesson 11).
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
// input_settings); the bridge's thread turns the bridge off (the controller let go first) or on (player 1's taken
// again) at its next round. doc: docs/dev/reference/settings.md#appliers-and-capabilities
void pad_hd_settings(void);
int pad_hd_on(void);                        // both switches are on now; any thread

void pad_hd_start(const HdBridge *b);       // the bridge is up (copied); its master switch already set to pad_hd_on()
// A controller whose family has an engine opened (its device's vibration kind is PAD_VIB_HD); `pad` is what the bridge
// knows it by (SDL's gamepad). After npad_device_add.
void pad_hd_add(PadDevice *d, void *pad);
void pad_hd_remove(PadDevice *d);           // it goes away: after npad_device_remove, before its pad is closed
void pad_hd_update(void);                   // each round of the bridge's thread: follows player 1 (one atomic read)
void pad_hd_stop(void);                     // the bridge goes away: the controller it plays is let go, none after
// One of RenHDrum's own options changed (its page): at the next update the controller it holds is asked again whether
// the bridge still plays it (the DualSense's Standard rumble type takes it off RenHDrum's engines: its motors then
// play its values) and moved between RenHDrum and its motors to match. The bridge's thread.
void pad_hd_recheck(void);
const PadDevice *pad_hd_driven(void);       // the controller RenHDrum plays now; NULL for none. Any thread
