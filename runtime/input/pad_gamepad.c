// A gamepad as a PadDevice (the Adapter between a source of gamepad readings and hid's controller seam).
// doc: docs/dev/reference/input.md#gamepads
//
// What the device is to the console comes from the controller table (pad_map.c, its family's row): a Nintendo
// controller its own kind, any other a Pro Controller. What it has comes from its description: sensors, rumble, player
// lights. No family is named in code here: every difference between families is a row or a capability.
#include "pad_gamepad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"

typedef struct {
    PadDevice dev;
    GpDesc desc;
    char name[160], lib_name[96];
    const GpFamily *family;
    GpSource src;
    GpFace face;
    // set under npad.c's lock (vibrate, set_player) and read by sample(), also under it
    PadVibration vib[2];
    int vib_new, player, player_shown;
    uint64_t rumble_ns;
    uint16_t rumble[2];
} Gamepad;

static void sample(PadDevice *d, uint64_t now, PadState *out) {
    Gamepad *g = d->state;
    GpReading r = {.battery_percent = -1};
    g->src.read(g->src.ctx, &r);
    pad_map_gamepad(&g->desc, d->kind, g->face, &r.raw, out);
    out->connected = r.connected;
    for (int k = 0; k < d->sensors && k < 2; k++)
        if (r.motion_valid >> k & 1) {
            pad_map_motion(r.accel[k], r.gyro[k], &out->motion[k]);
            out->motion_valid |= 1 << k;
        }
    out->battery = pad_map_battery(r.battery_percent);
    out->charging = r.charging, out->wired = r.wired;
    if (g->player != g->player_shown && g->src.lights) {
        g->src.lights(g->src.ctx, g->player);
        g->player_shown = g->player;
    }
    if (d->vibration == PAD_VIB_RUMBLE) {
        uint16_t low, high;
        pad_map_rumble(&g->vib[0], &g->vib[1], &low, &high);
        int changed = low != g->rumble[0] || high != g->rumble[1];
        if (changed || ((low || high) && now - g->rumble_ns >= GP_RUMBLE_REFRESH_NS)) {
            g->src.rumble(g->src.ctx, low, high, GP_RUMBLE_MS);
            g->rumble[0] = low, g->rumble[1] = high, g->rumble_ns = now;
        }
    }
}

static void vibrate(PadDevice *d, int side, const PadVibration *v) {
    Gamepad *g = d->state;
    if (side < 0 || side > 1) return;
    if (d->vibration == PAD_VIB_HD) {
        g->src.hd(g->src.ctx, side, v);
        return;
    }
    g->vib[side] = *v;
}

static void set_player(PadDevice *d, int player) { ((Gamepad *)d->state)->player = player; }

PadDevice *pad_gamepad_new(const GpDesc *desc, const GpSource *src, GpFace face) {
    Gamepad *g = calloc(1, sizeof *g);
    if (!g) rt_fatal("input: out of memory");
    g->desc = *desc, g->src = *src, g->face = face;
    snprintf(g->lib_name, sizeof g->lib_name, "%s", desc->name ? desc->name : "gamepad");
    g->desc.name = g->lib_name;
    g->family = pad_map_family_of(desc);
    snprintf(g->name, sizeof g->name, "%s (%s, %04x:%04x)", g->family->family, g->lib_name, desc->vendor,
             desc->product);
    int sensors = desc->sensors < 0 ? 0 : desc->sensors > 2 ? 2 : desc->sensors;
    if (g->family->kind != PAD_KIND_JOY_PAIR && sensors > 1) sensors = 1;
    PadVibKind vib = src->hd ? PAD_VIB_HD : desc->rumble && src->rumble ? PAD_VIB_RUMBLE : PAD_VIB_NONE;
    g->dev = (PadDevice){.name = g->name, .family = g->family->family, .kind = g->family->kind, .sensors = sensors,
                         .vibration = vib, .sample = sample, .vibrate = vib != PAD_VIB_NONE ? vibrate : NULL,
                         .set_player = desc->player_lights && src->lights ? set_player : NULL, .state = g};
    memcpy(g->dev.colors, g->family->colors, sizeof g->dev.colors);
    snprintf(g->dev.id, sizeof g->dev.id, "%s", desc->id ? desc->id : "");
    g->desc.id = g->dev.id;
    g->player_shown = -1;
    return &g->dev;
}

void pad_gamepad_free(PadDevice *d) { free(d ? d->state : NULL); }

const GpFamily *pad_gamepad_family(const PadDevice *d) { return ((const Gamepad *)d->state)->family; }
