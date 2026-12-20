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

// One per SDL slot, protected by the slot lock. One HID reader, including for split Joy-Cons.
typedef struct {
    GpReading latest;
    uint64_t session;
    uint32_t pressed;
    int32_t lt, rt;
} GpSamples;
void gp_samples_publish(GpSamples *s, const GpReading *r, uint64_t session);
void gp_samples_read(GpSamples *s, GpReading *out, uint64_t session);

// The source behind a gamepad device. Every call comes from the sampling thread with npad.c's lock held (a source may
// take a lock of its own inside: lock order npad.c's, then the source's), except hd, which comes from hid's IPC
// threads with npad.c's lock held: it must be safe on any thread and take no lock of input/.
typedef struct {
    void *ctx;
    void (*read)(void *ctx, GpReading *out);
    void (*rumble)(void *ctx, uint16_t low, uint16_t high, uint32_t ms);   // NULL: it has no plain rumble
    void (*lights)(void *ctx, int player);                                 // NULL: it shows no player number
    // Non-NULL: RenHDrum has an engine for it (its row's hd_rumble, the library loaded): while pad_gamepad_set_hd has
    // it on, the game's values go here as they come instead of to the motors.
    void (*hd)(void *ctx, int side, const PadVibration *v);
} GpSource;

// A device for the gamepad `desc` describes (copied; the name too), read through `src` (copied), its face buttons
// by `face`. Its family is the controller table's row for desc. Its vibration kind is PAD_VIB_HD when the source has
// an HD sink (it may still rumble plainly while RenHDrum drives another controller), else PAD_VIB_RUMBLE with motors.
// Plain rumble (rumble.c) is played by the sampling thread's rounds.
PadDevice *pad_gamepad_new(const GpDesc *desc, const GpSource *src, GpFace face);
void pad_gamepad_free(PadDevice *d);   // after npad_device_remove
const GpFamily *pad_gamepad_family(const PadDevice *d);
// Whether RenHDrum plays this controller's vibration now (pad_hd.c, on the gamepads thread; any thread may read it).
// On: the values go to the source's hd sink and the motors are stopped; off: the motors play them. Ignored for a
// source without an hd sink.
void pad_gamepad_set_hd(PadDevice *d, int on);
int pad_gamepad_hd(const PadDevice *d);
// Whether its last reading came by cable (1) or wirelessly (0), for HD rumble's page (pad_hd_page.c). Any thread.
int pad_gamepad_wired(const PadDevice *d);
