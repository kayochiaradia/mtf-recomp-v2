// The output layout. doc: docs/dev/reference/audio.md#speaker-layout
//
// The console's own renderer downmixes a 5.1 mix for a stereo TV itself (the server's DownMix6chTo2ch command, with
// the game's SetDownMixParameter coefficients); this mapping only runs when the PC's speakers differ from what the
// console's output sent. Its 6-to-2 coefficients are ITU-R BS.775's (front 1, center and surround 1/sqrt 2, LFE
// dropped): an assumption, since what the console's output stage does in that case was not measured.
#include "layout.h"

#include <string.h>

#define K_HALF_SQRT2 46341   // 1/sqrt(2) in 16.16 fixed point

int layout_parse(const char *s) {
    if (!strcmp(s, "auto")) return LAYOUT_AUTO;
    if (!strcmp(s, "stereo")) return LAYOUT_STEREO;
    if (!strcmp(s, "5.1")) return LAYOUT_SURROUND;
    if (!strcmp(s, "mono")) return LAYOUT_MONO;
    return -1;
}

const char *layout_name(int layout) {
    static const char *const N[] = {"auto", "stereo", "5.1", "mono"};
    return layout >= 0 && layout < 4 ? N[layout] : "?";
}

int layout_channels(int layout, int device_channels) {
    switch (layout) {
    case LAYOUT_SURROUND: return 6;
    case LAYOUT_MONO: return 1;
    case LAYOUT_STEREO: return 2;
    default: return device_channels >= 6 ? 6 : 2;
    }
}

static int16_t clamp16(int64_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

void layout_convert(const int32_t *in, int in_ch, int16_t *out, int out_ch, int n) {
    for (int t = 0; t < n; t++) {
        const int32_t *f = in + (int64_t)t * in_ch;
        int16_t *o = out + (int64_t)t * out_ch;
        int64_t l, r;
        if (in_ch >= 6) {   // L R C LFE Ls Rs
            l = f[0] + (((int64_t)f[2] + f[4]) * K_HALF_SQRT2 >> 16);
            r = f[1] + (((int64_t)f[2] + f[5]) * K_HALF_SQRT2 >> 16);
        } else if (in_ch >= 2) {
            l = f[0];
            r = f[1];
        } else {
            l = r = f[0];
        }
        if (out_ch == 6 && in_ch >= 6) {
            for (int c = 0; c < 6; c++) o[c] = clamp16(f[c]);
        } else if (out_ch == 6) {
            o[0] = clamp16(l);
            o[1] = clamp16(r);
            for (int c = 2; c < 6; c++) o[c] = 0;
        } else if (out_ch == 1) {
            o[0] = clamp16((l + r) / 2);
        } else {
            o[0] = clamp16(l);
            o[1] = clamp16(r);
        }
    }
}
