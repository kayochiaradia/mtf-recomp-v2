// A gamepad as a PadDevice: its description and a source of readings in, the console's controller out (the
// controller table, the mapping, rumble, player lights). The source is the platform's gamepad library (pad_sdl.c) or
// a self-test's synthetic device. doc: docs/dev/reference/input.md#gamepads
#pragma once
#include <stdint.h>

#include "pad.h"
#include "pad_map.h"

// What the source reads at a sample, in the library's terms.
typedef struct {
    int connected;               // 0: it went away
    GpRaw raw;
    int motion_valid;            // bit k: accel[k] and gyro[k] were read (k 1: a Joy-Con pair's right Joy-Con)
    float accel[2][3], gyro[2][3];   // m/s2 and rad/s, the library's axes (pad_map_motion)
    int battery_percent;         // -1 unknown
    int charging, wired;
} GpReading;

// The source behind a gamepad device. Every call comes from the sampling thread with npad.c's lock held (a source may
// take a lock of its own inside: lock order npad.c's, then the source's), except hd, which comes from hid's IPC
// threads with npad.c's lock held: it must be safe on any thread and take no lock of input/.
typedef struct {
    void *ctx;
    void (*read)(void *ctx, GpReading *out);
    void (*rumble)(void *ctx, uint16_t low, uint16_t high, uint32_t ms);   // NULL: it has no plain rumble
    void (*lights)(void *ctx, int player);                                 // NULL: it shows no player number
    void (*hd)(void *ctx, int side, const PadVibration *v);                // non-NULL: its vibration is HD rumble
} GpSource;

// A device for the gamepad `desc` describes (copied; the name too), read through `src` (copied), its face buttons
// by `face`. Its family is the controller table's row for desc.
PadDevice *pad_gamepad_new(const GpDesc *desc, const GpSource *src, GpFace face);
void pad_gamepad_free(PadDevice *d);   // after npad_device_remove
const GpFamily *pad_gamepad_family(const PadDevice *d);
// Plain rumble is played by the sampling thread: the values the game sent since the last sample, and every 100 ms
// again while one is not zero (the library stops a rumble after the time it was given).
#define GP_RUMBLE_MS 250u
#define GP_RUMBLE_REFRESH_NS 100000000ull
