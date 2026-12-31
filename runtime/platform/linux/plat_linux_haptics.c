// The volume of a wired DualSense's audio output (platform.h): nothing to hold on Linux, where RenHDrum is not used.
// doc: docs/dev/reference/input.md#a-wired-dualsenses-volume
#include "platform/platform.h"

PlatHaptics plat_haptics_hold(char *said, size_t cap) {
    (void)said, (void)cap;
    return PLAT_HAPTICS_NONE;
}
int plat_haptics_held(void) { return 0; }
void plat_haptics_release(void) {}
