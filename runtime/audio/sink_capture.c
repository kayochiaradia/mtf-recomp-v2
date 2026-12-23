// The capture sink: a decorator that also writes what the ADSP outputs to a WAV file (16-bit PCM), for tests and for
// checking the game's mix without listening. doc: docs/dev/reference/audio-sink.md#capture
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "sink.h"

typedef struct {
    AudioSink *inner;
    FILE *f;
    uint64_t frames, max;
    int rate, channels;
    char path[1024];
} Capture;

static void le32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static void le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

void sink_wav_header(uint8_t h[44], int rate, int channels, uint64_t frames) {
    uint32_t data = (uint32_t)(frames * (uint64_t)channels * 2);
    memcpy(h, "RIFF", 4);
    le32(h + 4, 36 + data);
    memcpy(h + 8, "WAVEfmt ", 8);
    le32(h + 16, 16);                                  // the fmt chunk's size
    le16(h + 20, 1);                                   // PCM
    le16(h + 22, (uint16_t)channels);
    le32(h + 24, (uint32_t)rate);
    le32(h + 28, (uint32_t)(rate * channels * 2));     // bytes per second
    le16(h + 32, (uint16_t)(channels * 2));            // block align
    le16(h + 34, 16);                                  // bits per sample
    memcpy(h + 36, "data", 4);
    le32(h + 40, data);
}

static void finish(Capture *c) {   // the header with the final length
    if (!c->f) return;
    uint8_t h[44];
    sink_wav_header(h, c->rate, c->channels, c->frames);
    fseek(c->f, 0, SEEK_SET);
    fwrite(h, 1, sizeof h, c->f);
    fclose(c->f);
    c->f = NULL;
    rt_log("audio: captured %llu frames (%.2f s) to %s", (unsigned long long)c->frames,
           (double)c->frames / c->rate, c->path);
}

static int cap_write(void *self, const int16_t *frames, int n) {
    Capture *c = self;
    if (c->f) {
        uint64_t k = c->max - c->frames < (uint64_t)n ? c->max - c->frames : (uint64_t)n;
        fwrite(frames, (size_t)c->channels * 2, (size_t)k, c->f);   // the host is little-endian, as WAV is
        c->frames += k;
        if (c->frames == c->max) finish(c);
    }
    return c->inner->ops->write(c->inner->self, frames, n);
}

static uint64_t cap_played(void *self) {
    Capture *c = self;
    return c->inner->ops->played(c->inner->self);
}

static void cap_close(void *self) {
    Capture *c = self;
    finish(c);
    sink_close(c->inner);
    free(c);
}

static const AudioSinkOps CAPTURE_OPS = {"capture", cap_write, cap_played, cap_close, NULL};

AudioSink *sink_capture_wrap(AudioSink *inner, const char *path, uint64_t max_frames) {
    FILE *f = fopen(path, "wb");
    if (!f) return NULL;
    uint8_t h[44];
    sink_wav_header(h, inner->rate, inner->channels, 0);
    fwrite(h, 1, sizeof h, f);
    Capture *c = calloc(1, sizeof *c);
    AudioSink *s = calloc(1, sizeof *s);
    if (!c || !s) rt_fatal("audio: no host memory for the capture");
    *c = (Capture){inner, f, 0, max_frames, inner->rate, inner->channels, {0}};
    snprintf(c->path, sizeof c->path, "%s", path);
    *s = (AudioSink){&CAPTURE_OPS, c, inner->rate, inner->channels, inner->queue};
    return s;
}
