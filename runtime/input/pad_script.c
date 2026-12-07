// The scripted Pro Controller: buttons and sticks from a text file, by time since the run started.
// doc: docs/dev/reference/input.md#pad-scripts
//
// One step per line: `<seconds> <what>`, where what is `-` (nothing held) or names joined by `+`: A B X Y L R ZL ZR
// PLUS MINUS LEFT UP RIGHT DOWN LS RS (the buttons) and LX=<v> LY=<v> RX=<v> RY=<v> (sticks, -1..1). A step holds
// until the next one; `#` starts a comment. Times must not go back. Example: `2.0 A` then `2.1 -` taps A at 2 s.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "pad.h"

typedef struct { uint64_t at_ns; PadState s; } Step;
typedef struct { Step *steps; int n; } Script;

static const struct { const char *name; uint64_t bit; } NAMES[] = {
    {"A", PAD_A}, {"B", PAD_B}, {"X", PAD_X}, {"Y", PAD_Y}, {"L", PAD_L}, {"R", PAD_R}, {"ZL", PAD_ZL},
    {"ZR", PAD_ZR}, {"PLUS", PAD_PLUS}, {"MINUS", PAD_MINUS}, {"LEFT", PAD_LEFT}, {"UP", PAD_UP},
    {"RIGHT", PAD_RIGHT}, {"DOWN", PAD_DOWN}, {"LS", PAD_STICK_L}, {"RS", PAD_STICK_R},
};

static int parse_item(const char *it, PadState *s) {
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++)
        if (!strcmp(it, NAMES[i].name)) return s->buttons |= NAMES[i].bit, 1;
    static const char *const AXES[] = {"LX=", "LY=", "RX=", "RY="};
    int32_t *axis[] = {&s->lx, &s->ly, &s->rx, &s->ry};
    for (int k = 0; k < 4; k++)
        if (!strncmp(it, AXES[k], 3)) {
            char *end;
            double v = strtod(it + 3, &end);
            if (*end || v < -1 || v > 1) return 0;
            *axis[k] = (int32_t)(v * PAD_STICK_MAX);
            return 1;
        }
    return 0;
}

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
        if (*end || at < last || !what) rt_fatal("pad script %s:%d: want `<seconds, not going back> <what>`", path, no);
        last = at;
        Step st = {(uint64_t)(at * 1e9), {0}};
        if (strcmp(what, "-"))
            for (char *it = strtok(what, "+"); it; it = strtok(NULL, "+"))
                if (!parse_item(it, &st.s)) rt_fatal("pad script %s:%d: `%s` is no button or stick", path, no, it);
        if (!(sc->steps = realloc(sc->steps, (size_t)(sc->n + 1) * sizeof *sc->steps))) rt_fatal("pad script: out of memory");
        sc->steps[sc->n++] = st;
    }
    fclose(f);
    rt_log("input: pad script %s, %d steps", path, sc->n);
}

static void sample(PadDevice *d, uint64_t t, PadState *out) {
    const Script *sc = d->state;
    memset(out, 0, sizeof *out);
    for (int i = 0; i < sc->n && sc->steps[i].at_ns <= t; i++) *out = sc->steps[i].s;
}

PadDevice *pad_script_new(const char *path) {
    PadDevice *d = calloc(1, sizeof *d);
    Script *sc = calloc(1, sizeof *sc);
    if (!d || !sc) rt_fatal("input: out of memory");
    if (path && *path) load(sc, path);
    // A Pro Controller: FullKey style and device type; its colours are the black body and grey buttons of the Switch
    // Pro Controller (an assumption: no Switch 2 controller was read; input.md#known-problems).
    *d = (PadDevice){"Pro Controller (script)", 1u << 0, 1u << 0, 0xFF323232u, 0xFFE6E6E6u, sample, sc};
    return d;
}
