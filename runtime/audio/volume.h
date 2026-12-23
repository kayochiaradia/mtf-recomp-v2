// The player's volume on the sound that leaves for the device, and silence while the window is in the background.
// doc: docs/dev/reference/audio.md#volume
#pragma once
#include <stdint.h>

void volume_settings(void);   // the settings read, and followed while the game runs
// The gain wanted now, 0..1: the volume setting, or 0 with the background option on and the window out of focus.
float volume_wanted(int percent, int background_mute, int window_open, int focused);
// The gain moves from *gain to wanted over the n frames, so that a change is never a click.
void volume_apply(int16_t *pcm, int channels, int n, float *gain, float wanted);
void volume_frame(int16_t *pcm, int channels, int n);   // both, with the settings and the window as they are
