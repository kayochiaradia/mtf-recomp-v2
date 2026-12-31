// The game's own vibration values, counted and logged (see vibration_note.h). doc: docs/dev/reference/input.md#vibration
#include "vibration_note.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/draw_skip.h"
#include "base/log.h"

// For the exit report: whether the game vibrates in play at all decides what RenHDrum's Haptics+ is worth here, and an
// amplitude above 1 or a frequency in no rumble band means the values are read wrongly.
static struct {
    uint64_t values, moving;   // played; of them, those with an amplitude in some band
    float amp, lo, hi;         // the largest amplitude; the lowest and highest frequency sent with one
    FILE *log;                 // MTF_DIAG_VIBRATION_LOG=file: each value that is not neutral, with its step
    int asked;
} g;

static void log_value(int npad, int side, const PadVibration *v) {
    const char *path = g.asked ? NULL : getenv("MTF_DIAG_VIBRATION_LOG");
    g.asked = 1;
    if (path && *path) {
        if ((g.log = fopen(path, "w"))) {
            setvbuf(g.log, NULL, _IOFBF, 1 << 16);
            fprintf(g.log, "# step\tnpad\tside\tamp_low\thz_low\tamp_high\thz_high\n");
        } else {
            rt_say("hid: cannot write the vibration log %s; the run goes on without it", path);
        }
    }
    if (g.log && (v->amp_low > 0 || v->amp_high > 0))
        fprintf(g.log, "%llu\t%d\t%d\t%.4f\t%.1f\t%.4f\t%.1f\n", (unsigned long long)draw_skip_step(), npad, side,
                (double)v->amp_low, (double)v->freq_low, (double)v->amp_high, (double)v->freq_high);
}

void vibration_note(int npad, int side, const PadVibration *v) {
    const float amp[2] = {v->amp_low, v->amp_high}, freq[2] = {v->freq_low, v->freq_high};
    int moving = 0;
    for (int k = 0; k < 2; k++) {
        if (!(amp[k] > 0)) continue;
        if (amp[k] > g.amp) g.amp = amp[k];
        if (!g.moving && !moving) g.lo = g.hi = freq[k];
        if (freq[k] < g.lo) g.lo = freq[k];
        if (freq[k] > g.hi) g.hi = freq[k];
        moving = 1;
    }
    g.values++, g.moving += (uint64_t)moving;
    log_value(npad, side, v);
}

void vibration_note_report(void) {
    if (g.values)
        rt_log("hid: vibration values: %llu of %llu not neutral, amplitude up to %.3f, frequencies %.0f to %.0f Hz",
               (unsigned long long)g.moving, (unsigned long long)g.values, (double)g.amp, (double)g.lo, (double)g.hi);
    if (g.log) fflush(g.log);
}
