// Audio output on Linux: PulseAudio's simple API (PipeWire serves it too), loaded at run time so the runtime needs no
// audio library to build or start. doc: docs/dev/reference/audio-sink.md
//
// Written for mtf-recomp-v2 from PulseAudio's public headers (pulse/simple.h, pulse/sample.h, pulse/channelmap.h: the
// structures and enum values below are theirs). pa_simple_write blocks when the server's buffer is full; the frames
// played are those written minus the latency the server reports (pa_simple_get_latency).
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/platform.h"

typedef struct { int format; uint32_t rate; uint8_t channels; } PaSampleSpec;              // pa_sample_spec
typedef struct { uint8_t channels; int map[32]; } PaChannelMap;                           // pa_channel_map
typedef struct { uint32_t maxlength, tlength, prebuf, minreq, fragsize; } PaBufferAttr;   // pa_buffer_attr
enum { PA_STREAM_PLAYBACK = 1, PA_SAMPLE_S16LE = 3 };
enum { POS_MONO = 0, POS_FL = 1, POS_FR = 2, POS_FC = 3, POS_RL = 5, POS_RR = 6, POS_LFE = 7 };

static struct {
    int tried, ok;
    void *(*new_)(const char *server, const char *name, int dir, const char *dev, const char *stream,
                  const PaSampleSpec *ss, const PaChannelMap *map, const PaBufferAttr *attr, int *error);
    int (*write)(void *s, const void *data, size_t bytes, int *error);
    uint64_t (*latency)(void *s, int *error);
    void (*free_)(void *s);
} pa;

struct PlatAudio { void *s; int channels, rate; uint64_t written; int failed; };   // failed: atomic

static int load(char *why, size_t cap) {
    if (!pa.tried) {
        pa.tried = 1;
        void *h = dlopen("libpulse-simple.so.0", RTLD_NOW | RTLD_LOCAL);
        if (h) {
            *(void **)&pa.new_ = dlsym(h, "pa_simple_new");
            *(void **)&pa.write = dlsym(h, "pa_simple_write");
            *(void **)&pa.latency = dlsym(h, "pa_simple_get_latency");
            *(void **)&pa.free_ = dlsym(h, "pa_simple_free");
            pa.ok = pa.new_ && pa.write && pa.latency && pa.free_;
        }
    }
    if (!pa.ok) snprintf(why, cap, "libpulse-simple.so.0 (PulseAudio or PipeWire's pulse server) is not installed");
    return pa.ok;
}

int plat_audio_device_channels(void) { return 0; }   // the simple API does not say; "auto" gives stereo

PlatAudio *plat_audio_open(int rate, int channels, char *why, size_t cap) {
    if (!load(why, cap)) return NULL;
    PaSampleSpec ss = {PA_SAMPLE_S16LE, (uint32_t)rate, (uint8_t)channels};
    PaChannelMap map = {(uint8_t)channels, {0}};
    static const int six[6] = {POS_FL, POS_FR, POS_FC, POS_LFE, POS_RL, POS_RR};
    for (int i = 0; i < channels && i < 6; i++) map.map[i] = channels == 1 ? POS_MONO : six[i];
    PlatAudioQueue q = plat_audio_queue(rate);
    uint32_t frame = (uint32_t)channels * 2;
    PaBufferAttr attr = {(uint32_t)-1, q.target * frame, q.prebuf * frame, q.minreq * frame, (uint32_t)-1};
    int err = 0;
    void *s = pa.new_(NULL, "mtf-recomp", PA_STREAM_PLAYBACK, NULL, "game", &ss, &map, &attr, &err);
    if (!s) {
        snprintf(why, cap, "the PulseAudio server refused %d channels at %d Hz (error %d)", channels, rate, err);
        return NULL;
    }
    PlatAudio *a = calloc(1, sizeof *a);
    if (!a) {
        pa.free_(s);
        snprintf(why, cap, "no host memory");
        return NULL;
    }
    *a = (PlatAudio){s, channels, rate, 0, 0};
    return a;
}

int plat_audio_write(PlatAudio *a, const int16_t *frames, int n) {
    int err = 0;
    if (pa.write(a->s, frames, (size_t)n * (size_t)a->channels * 2, &err) < 0) {
        __atomic_store_n(&a->failed, 1, __ATOMIC_RELEASE);
        return 0;
    }
    a->written += (uint64_t)n;
    return n;
}

uint64_t plat_audio_played(PlatAudio *a) {
    int err = 0;
    uint64_t us = pa.latency(a->s, &err);
    uint64_t queued = us * (uint64_t)a->rate / 1000000u;
    return queued < a->written ? a->written - queued : 0;
}

// What was asked for: the simple API does not say what the server takes at a time.
int plat_audio_period(PlatAudio *a) { return (int)plat_audio_queue(a->rate).period; }

int plat_audio_lost(PlatAudio *a) { return __atomic_load_n(&a->failed, __ATOMIC_ACQUIRE); }

void plat_audio_close(PlatAudio *a) {
    if (!a) return;
    pa.free_(a->s);
    free(a);
}
