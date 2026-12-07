// The output layout: the channels of the console's audio output (what its DeviceSink sends) mapped to the PC's
// speakers as the player's "Speaker layout" setting asks. doc: docs/dev/reference/audio.md#speaker-layout
#pragma once
#include <stdint.h>

enum { LAYOUT_AUTO, LAYOUT_STEREO, LAYOUT_SURROUND, LAYOUT_MONO };

int layout_parse(const char *s);                 // "auto", "stereo", "5.1", "mono"; -1 otherwise
const char *layout_name(int layout);
// The host channel count for a layout; auto: 6 when the device has 6 or more channels, else 2.
int layout_channels(int layout, int device_channels);

// Converts n frames of `in_ch` channels (the console's order: L, R, C, LFE, Ls, Rs; int32 mix samples, the range of
// 16-bit PCM) to `out_ch` channels of 16-bit PCM (out_ch 1: mono, the average of the stereo pair), clamping.
void layout_convert(const int32_t *in, int in_ch, int16_t *out, int out_ch, int n);
