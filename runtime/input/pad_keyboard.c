// The keyboard as a Pro Controller: the keys the game's window receives (platform.h, plat_keys_sample), through the
// keyboard map (pad_map.c). doc: docs/user/controllers.md#the-keyboard
#include <stdlib.h>

#include "base/log.h"
#include "dispatch.h"
#include "input.h"
#include "pad_map.h"

static void sample(PadDevice *d, uint64_t t, PadState *out) {
    (void)t;
    uint8_t down[PLAT_KEY_COUNT];
    plat_keys_sample(down);
    pad_map_keys_sample(d->state, down, out);
}

PadDevice *pad_keyboard_new(const char *map_spec) {
    PadDevice *d = calloc(1, sizeof *d);
    KeyMap *m = calloc(1, sizeof *m);
    if (!d || !m) rt_fatal("input: out of memory");
    char why[300];
    if (!pad_map_keyboard(map_spec, m, why, sizeof why)) {
        rt_say("input: keyboard-map: %s; the default keys are used", why);
        pad_map_keyboard("default", m, why, sizeof why);
    }
    // A Pro Controller with the scripted one's colours (pad_script.c); a keyboard has no sensor (hid reports the
    // six-axis sensor unconnected), no actuator and no player lights.
    *d = (PadDevice){.name = "Keyboard", .id = "keyboard", .family = PAD_FAMILY_KEYBOARD, .kind = PAD_KIND_FULL,
                     .colors = {0xFF323232u, 0xFFE6E6E6u}, .sample = sample, .state = m};
    return d;
}
