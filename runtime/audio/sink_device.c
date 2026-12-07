// The device sink: the default output device, through platform.h (WASAPI on Windows, PulseAudio on Linux).
// doc: docs/dev/reference/audio-sink.md#device
#include <stdlib.h>

#include "base/log.h"
#include "dispatch.h"
#include "platform/platform.h"
#include "sink.h"

static int dev_write(void *self, const int16_t *frames, int n) { return plat_audio_write(self, frames, n); }
static uint64_t dev_played(void *self) { return plat_audio_played(self); }
static void dev_close(void *self) { plat_audio_close(self); }

static const AudioSinkOps DEVICE_OPS = {"device", dev_write, dev_played, dev_close};

AudioSink *sink_device_new(int rate, int channels, char *why, uint64_t cap) {
    PlatAudio *a = plat_audio_open(rate, channels, why, (size_t)cap);
    if (!a) return NULL;
    AudioSink *s = calloc(1, sizeof *s);
    if (!s) rt_fatal("audio: no host memory for the device sink");
    *s = (AudioSink){&DEVICE_OPS, a, rate, channels, 2 * plat_audio_period(a)};   // the pass under way and the next
    return s;
}
