// The volume HD rumble needs from Windows while RenHDrum plays a wired DualSense, and the player's own put back after.
// doc: docs/dev/reference/input.md#a-wired-dualsenses-volume
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "platform/platform.h"

typedef struct {
    PlatHaptics (*hold)(char *said, size_t cap);
    int (*held)(void);
    void (*release)(void);
} HdVolume;   // the platform's (platform.h, plat_haptics_*); a fake in the self-tests

// All on the gamepads thread. NULL: the platform's. One start and one stop for each controller.
void pad_hd_volume_start(const HdVolume *v);     // RenHDrum plays one more wired DualSense
void pad_hd_volume_pump(uint64_t now_ns);        // each round
int pad_hd_volume_own(void);                     // 1: a wired DualSense is the player's own audio output
void pad_hd_volume_stop(void);                   // one fewer; after the last, the player's volumes are back
