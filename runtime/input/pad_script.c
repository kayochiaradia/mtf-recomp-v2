// The scripted Pro Controller: buttons, sticks, motion and connection from a text file, by time since the run started.
// doc: docs/dev/reference/input.md#pad-scripts
//
// One step per line: `<seconds> <what>`, where what is `-` (nothing held) or items joined by `+`: A B X Y L R ZL ZR
// PLUS MINUS LEFT UP RIGHT DOWN LS RS (the buttons), LX=<v> LY=<v> RX=<v> RY=<v> (sticks, -1..1), AX= AY= AZ= (the
// acceleration in G) and GX= GY= GZ= (the angular velocity in revolutions a second) for motion, and OFF (the controller
// turned off until a later step without OFF). A step holds until the next one; `#` starts a comment. Times must not
// go back. Example: `2.0 A` then `2.1 -` taps A at 2 s. Without motion items the controller lies flat at rest.
// KEY=<name> (a key of the keyboard-map option's names: F1, F11, ESCAPE, ENTER...) holds that keyboard key during the
// step, as the window reports a key: what a route needs to drive the settings menu and full screen
// (docs/dev/reference/input.md#pad-scripts).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "pad.h"
#include "pad_map.h"

#define STEP_KEYS 4
typedef struct { uint64_t at_ns; PadState s; PlatKey keys[STEP_KEYS]; } Step;
typedef struct { Step *steps; int n, at; } Script;   // at: the step whose keys are held now (-1: none yet)

static const struct { const char *name; uint64_t bit; } NAMES[] = {
    {"A", PAD_A}, {"B", PAD_B}, {"X", PAD_X}, {"Y", PAD_Y}, {"L", PAD_L}, {"R", PAD_R}, {"ZL", PAD_ZL},
    {"ZR", PAD_ZR}, {"PLUS", PAD_PLUS}, {"MINUS", PAD_MINUS}, {"LEFT", PAD_LEFT}, {"UP", PAD_UP},
    {"RIGHT", PAD_RIGHT}, {"DOWN", PAD_DOWN}, {"LS", PAD_STICK_L}, {"RS", PAD_STICK_R},
};

// `name=<v>` with v in [lo, hi]
static int number(const char *it, const char *name, double lo, double hi, double *v) {
    size_t n = strlen(name);
    if (strncmp(it, name, n)) return 0;
    char *end;
    *v = strtod(it + n, &end);
    return end != it + n && !*end && *v >= lo && *v <= hi ? 1 : -1;
}

static int parse_key(const char *it, Step *st) {
    PlatKey k = pad_map_key_named(it + 4);
    for (int i = 0; k != PLAT_KEY_NONE && i < STEP_KEYS; i++)
        if (st->keys[i] == PLAT_KEY_NONE) return st->keys[i] = k, 1;
    return 0;
}

static int parse_item(const char *it, PadState *s) {
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++)
        if (!strcmp(it, NAMES[i].name)) return s->buttons |= NAMES[i].bit, 1;
    if (!strcmp(it, "OFF")) return s->connected = 0, 1;
    static const char *const AXES[] = {"LX=", "LY=", "RX=", "RY="};
    int32_t *axis[] = {&s->lx, &s->ly, &s->rx, &s->ry};
    double v;
    for (int k = 0; k < 4; k++) {
        int r = number(it, AXES[k], -1, 1, &v);
        if (r) return r > 0 ? (*axis[k] = (int32_t)(v * PAD_STICK_MAX), 1) : 0;
    }
    // motion: 16 G and 8 revolutions a second bound what a controller's sensors measure (input.md#six-axis-sensors)
    static const char *const MOTION[] = {"AX=", "AY=", "AZ=", "GX=", "GY=", "GZ="};
    for (int k = 0; k < 6; k++) {
        int r = number(it, MOTION[k], k < 3 ? -16 : -8, k < 3 ? 16 : 8, &v);
        if (!r) continue;
        if (r < 0) return 0;
        if (!s->motion_valid) s->motion_valid = 1, s->motion[0] = (PadMotion){{0, 0, -1}, {0, 0, 0}};
        if (k < 3) s->motion[0].accel[k] = (float)v;
        else s->motion[0].gyro[k - 3] = (float)v;
        return 1;
    }
    return 0;
}

// doc: docs/dev/reference/input.md#pad-scripts
static void load(Script *sc, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) rt_fatal("pad script %s: cannot open it", path);
    char line[512];
    int no = 0;
    double last = 0;
    while (fgets(line, sizeof line, f)) {
        no++;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *t = strtok(line, " \t\r\n");
        if (!t) continue;
        char *end;
        double at = strtod(t, &end);
        char *what = strtok(NULL, " \t\r\n");
        // 2^64 is exact as a double. UINT64_MAX would round up to the first invalid timestamp.
        if (*end || !(at >= last && at * 1e9 < 0x1p64) || !what || strtok(NULL, " \t\r\n"))
            rt_fatal("pad script %s:%d: expected increasing or equal seconds and one control field", path, no);
        if (*what == '+' || what[strlen(what) - 1] == '+' || strstr(what, "++"))
            rt_fatal("pad script %s:%d: empty control", path, no);
        last = at;
        Step st = {.at_ns = (uint64_t)(at * 1e9), .s = {.connected = 1, .battery = PAD_BATTERY_UNKNOWN}};
        if (strcmp(what, "-"))
            for (char *it = strtok(what, "+"); it; it = strtok(NULL, "+"))
                if (!(strncmp(it, "KEY=", 4) ? parse_item(it, &st.s) : parse_key(it, &st)))
                    rt_fatal("pad script %s:%d: `%s` is no button, stick, motion, key or OFF", path, no, it);
        if (!(sc->steps = realloc(sc->steps, (size_t)(sc->n + 1) * sizeof *sc->steps))) rt_fatal("pad script: out of memory");
        sc->steps[sc->n++] = st;
    }
    if (ferror(f)) rt_fatal("pad script %s: read failed after line %d", path, no);
    fclose(f);
    rt_log("input: pad script %s, %d steps", path, sc->n);
}

// The keys of the step in force are held from its first sample to the next step's (hid's sampling thread).
static void keys_follow(Script *sc, int at) {
    if (at == sc->at) return;
    for (int k = 0; sc->at >= 0 && k < STEP_KEYS; k++)
        if (sc->steps[sc->at].keys[k] != PLAT_KEY_NONE) plat_key_set(sc->steps[sc->at].keys[k], 0);
    for (int k = 0; at >= 0 && k < STEP_KEYS; k++)
        if (sc->steps[at].keys[k] != PLAT_KEY_NONE) plat_key_set(sc->steps[at].keys[k], 1);
    sc->at = at;
}

static void sample(PadDevice *d, uint64_t t, PadState *out) {
    Script *sc = d->state;
    *out = (PadState){.connected = 1, .battery = PAD_BATTERY_UNKNOWN};
    int at = -1;
    for (int i = 0; i < sc->n && sc->steps[i].at_ns <= t; i++) *out = sc->steps[i].s, at = i;
    keys_follow(sc, at);
}

PadDevice *pad_script_new(const char *path) {
    PadDevice *d = calloc(1, sizeof *d);
    Script *sc = calloc(1, sizeof *sc);
    if (!d || !sc) rt_fatal("input: out of memory");
    sc->at = -1;
    if (path && *path) load(sc, path);
    // A Pro Controller with its sensor (lying at rest unless the script moves it); its colours are the black body and
    // grey buttons of the Switch Pro Controller (an assumption: no Switch 2 controller was read;
    // input.md#known-problems). It has no actuator and no player lights.
    *d = (PadDevice){.name = "Pro Controller (script)", .family = PAD_FAMILY_SCRIPT, .kind = PAD_KIND_FULL,
                     .sensors = 1, .colors = {0xFF323232u, 0xFFE6E6E6u}, .sample = sample, .state = sc};
    snprintf(d->id, sizeof d->id, "script");   // input.c numbers them: "script1", "script2".. in the option's order
    return d;
}
