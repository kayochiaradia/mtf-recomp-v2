// A gamepad as a PadDevice (the Adapter between a source of gamepad readings and hid's controller seam).
// doc: docs/dev/reference/input.md#gamepads
//
// What the device is to the console comes from the controller table (pad_map.c, its family's row): a Nintendo
// controller its own kind, any other a Pro Controller. What it has comes from its description: sensors, rumble, player
// lights. No family is named in code here: every difference between families is a row or a capability.
//
// Vibration goes one of two ways (input.md#vibration): to RenHDrum while it drives this controller (pad_hd.c switches
// that, pad_gamepad_set_hd), else to the controller's motors through plain rumble (rumble.c), played by hid's
// sampling rounds. The values are kept for the motors either way, so the motors take over at once when RenHDrum lets
// the controller go.
#include "pad_gamepad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "platform/platform.h"
#include "rumble.h"

// SDL polls twice per HID interval. Keep rising edges until HID sees them once. Holding a button
// across another poll must not turn a later release into one more press.
// doc: docs/dev/reference/input.md#gamepads
static void neutral(GpSamples *s) {
    s->latest.raw = (GpRaw){0};
    s->latest.motion_valid = 0;
    s->pressed = 0;
    s->lt = s->rt = 0;
}

void gp_samples_publish(GpSamples *s, const GpReading *r, uint64_t session) {
    if (s->session != session) neutral(s);
    s->session = session;
    const GpRaw *last = &s->latest.raw;
    if (session && r->connected) {
        s->pressed |= r->raw.buttons & ~last->buttons;
        if (r->raw.lt > GP_TRIGGER_PRESS && last->lt <= GP_TRIGGER_PRESS) s->lt = r->raw.lt;
        if (r->raw.rt > GP_TRIGGER_PRESS && last->rt <= GP_TRIGGER_PRESS) s->rt = r->raw.rt;
    }
    s->latest = *r;
    if (!session || !r->connected) neutral(s);
}

void gp_samples_read(GpSamples *s, GpReading *out, uint64_t session) {
    if (!session || session != s->session) neutral(s);
    *out = s->latest;
    out->raw.buttons |= s->pressed;
    if (s->lt && out->raw.lt <= GP_TRIGGER_PRESS) out->raw.lt = s->lt;
    if (s->rt && out->raw.rt <= GP_TRIGGER_PRESS) out->raw.rt = s->rt;
    s->pressed = 0;
    s->lt = s->rt = 0;
}

// The idea of asking the gamepads' thread at the game's read, sharing a young sample and letting nobody wait again
// until a late thread answers is mkw-recomp's (runtime/input/input.c @ f2789d61, MIT: THIRD_PARTY_NOTICES.md); our code.
// doc: docs/dev/reference/input.md#a-sample-when-the-game-reads
#define ASK_SPIN_NS 200000ull    // the usual answer comes in well under this: no sleep, whose end can be 0.5 ms late
#define ASK_SLEEP_NS 100000ull
int gp_ask(GpAsk *a, void (*wake)(void)) {
    uint64_t t0 = plat_now_ns(), at = __atomic_load_n(&a->at_ns, __ATOMIC_ACQUIRE);
    if (at && t0 < at + GP_ASK_SHARE_NS) return 1;
    uint64_t want = __atomic_add_fetch(&a->want, 1, __ATOMIC_ACQ_REL);
    if (wake) wake();
    if (__atomic_load_n(&a->late_ns, __ATOMIC_ACQUIRE)) return 0;
    while (__atomic_load_n(&a->have, __ATOMIC_ACQUIRE) < want) {
        uint64_t spent = plat_now_ns() - t0;
        if (spent >= GP_ASK_WAIT_NS) {
            // an answer that comes between the look and this store leaves it set until the next answer, 2 ms later
            __atomic_store_n(&a->late_ns, t0, __ATOMIC_RELEASE);
            return 0;
        }
        if (spent < ASK_SPIN_NS) __builtin_ia32_pause();
        else plat_sleep_ns(ASK_SLEEP_NS);
    }
    return 1;
}

int gp_ask_waits(const GpAsk *a) {
    return __atomic_load_n(&a->have, __ATOMIC_ACQUIRE) < __atomic_load_n(&a->want, __ATOMIC_ACQUIRE);
}

uint64_t gp_answer(GpAsk *a, uint64_t want, uint64_t at_ns) {
    __atomic_store_n(&a->at_ns, at_ns, __ATOMIC_RELEASE);
    __atomic_store_n(&a->have, want, __ATOMIC_RELEASE);
    uint64_t late = __atomic_exchange_n(&a->late_ns, 0, __ATOMIC_ACQ_REL);
    return late ? plat_now_ns() - late : 0;
}

int gp_slow(GpSlow *s, const char *call, uint64_t took, uint64_t now, uint32_t *unsaid) {
    if (took < GP_SLOW_NS) return 0;
    size_t i = 0, n = sizeof s->row / sizeof *s->row;
    while (i < n - 1 && s->row[i].call && strcmp(s->row[i].call, call)) i++;   // the last row: every other name
    int first = !s->row[i].call;
    s->row[i].call = call;
    if (!first && now - s->row[i].said_ns < GP_SLOW_EVERY_NS) return s->row[i].unsaid++, 0;
    *unsaid = s->row[i].unsaid;
    s->row[i].unsaid = 0, s->row[i].said_ns = now;
    return 1;
}

typedef struct {
    PadDevice dev;
    GpDesc desc;
    char name[160], lib_name[96];
    const GpFamily *family;
    GpSource src;
    GpFace face;
    int motors;          // it has motors plain rumble can drive
    int hd;              // atomic: RenHDrum drives its vibration now (pad_gamepad_set_hd)
    int wired;           // atomic: its last reading came by cable
    // set under npad.c's lock (vibrate, set_player) and read by sample(), also under it
    Rumble rumble;
    int player, player_shown;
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
    __atomic_store_n(&g->wired, r.wired, __ATOMIC_RELAXED);
    if (g->player != g->player_shown && g->src.lights) {
        g->src.lights(g->src.ctx, g->player);
        g->player_shown = g->player;
    }
    uint16_t low, high;
    uint32_t ms;
    if (g->motors && rumble_round(&g->rumble, now, __atomic_load_n(&g->hd, __ATOMIC_ACQUIRE), &low, &high, &ms))
        g->src.rumble(g->src.ctx, low, high, ms);
}

static void vibrate(PadDevice *d, int side, const PadVibration *v) {
    Gamepad *g = d->state;
    if (side < 0 || side > 1) return;
    if (__atomic_load_n(&g->hd, __ATOMIC_ACQUIRE)) g->src.hd(g->src.ctx, side, v);   // RenHDrum: the values as they come
    rumble_value(&g->rumble, side, v);
}

static PadVibLaw vib_law(const PadDevice *d) {
    if (!pad_gamepad_hd(d)) return PAD_LAW_MOTORS;
    return pad_gamepad_family(d)->hd_rumble & HD_DUALSENSE ? PAD_LAW_DUALSENSE : PAD_LAW_LINEAR;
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
    g->motors = desc->rumble && src->rumble;
    PadVibKind vib = src->hd ? PAD_VIB_HD : g->motors ? PAD_VIB_RUMBLE : PAD_VIB_NONE;
    g->dev = (PadDevice){.name = g->name, .family = g->family->family, .kind = g->family->kind, .sensors = sensors,
                         .vibration = vib, .sample = sample, .vibrate = vib != PAD_VIB_NONE ? vibrate : NULL,
                         .vib_law = vib_law,
                         .set_player = desc->player_lights && src->lights ? set_player : NULL, .state = g};
    // one Joy-Con has half of the buttons: a swap with the other half's would leave it without some
    g->dev.own_layout = g->family->kind == PAD_KIND_FULL || g->family->kind == PAD_KIND_JOY_PAIR;
    memcpy(g->dev.colors, g->family->colors, sizeof g->dev.colors);
    snprintf(g->dev.id, sizeof g->dev.id, "%s", desc->id ? desc->id : "");
    g->desc.id = g->dev.id;
    g->player_shown = -1;
    return &g->dev;
}

void pad_gamepad_free(PadDevice *d) { free(d ? d->state : NULL); }

const GpFamily *pad_gamepad_family(const PadDevice *d) { return ((const Gamepad *)d->state)->family; }

void pad_gamepad_set_hd(PadDevice *d, int on) {
    Gamepad *g = d->state;
    if (on && !g->src.hd) return;   // a source without RenHDrum's sink
    __atomic_store_n(&g->hd, on != 0, __ATOMIC_RELEASE);
}

int pad_gamepad_hd(const PadDevice *d) { return __atomic_load_n(&((Gamepad *)d->state)->hd, __ATOMIC_ACQUIRE); }

int pad_gamepad_wired(const PadDevice *d) { return __atomic_load_n(&((Gamepad *)d->state)->wired, __ATOMIC_RELAXED); }
