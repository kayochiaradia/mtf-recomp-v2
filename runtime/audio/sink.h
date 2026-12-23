// AudioSink: where the console's audio output goes on the PC (ARCHITECTURE.md section 4). The ADSP (adsp.c) writes
// 5 ms frames of 16-bit PCM to one sink and paces itself on the frames the sink has played, so the renderer's period
// follows the sink's clock (the device's, or the host clock for the null sink) and never drifts from it.
// doc: docs/dev/reference/audio-sink.md
#pragma once
#include <stdint.h>

typedef struct AudioSinkOps AudioSinkOps;
// queue: frames the sink needs queued ahead of what it plays so it never runs dry between two of its own passes (a
// device takes its buffer a period at a time); 0 when the ADSP's own depth is enough. It can change with the device.
typedef struct { const AudioSinkOps *ops; void *self; int rate, channels, queue; } AudioSink;

struct AudioSinkOps {
    const char *name;
    // Queues n interleaved frames; returns the frames taken (a full device takes fewer; the rest is dropped and
    // counted by the caller).
    int (*write)(void *self, const int16_t *frames, int n);
    uint64_t (*played)(void *self);   // frames played since the sink opened (monotonic)
    void (*close)(void *self);
    // The sink no longer plays where it should (its device went away, or is no longer the default one). NULL: never.
    // Called from another thread than write and played.
    int (*lost)(void *self);
};

// No device: frames are dropped as the host clock "plays" them, which keeps the console's timing. When the writer
// falls behind the clock, the clock waits for it (as a device that ran dry starts again from silence).
AudioSink *sink_null_new(int rate, int channels);
// The default output device (platform.h), followed: unplugged or replaced while the game runs, the sound goes on on
// the next one (sink_follow_new). When there is none now, why says why and the null clock runs until there is.
AudioSink *sink_device_new(int rate, int channels, char *why, uint64_t cap);
// A sink over open()'s, which it replaces while the game runs: one that is lost, refuses a frame or plays nothing for a
// second gives way to the null sink's clock, and open is tried again every retry_ns on a thread of its own. The first
// open is made here; when it fails, why says why and the null clock runs until one succeeds. Never NULL.
// doc: docs/dev/reference/audio-sink.md#a-device-that-goes-away
typedef AudioSink *(*AudioSinkOpen)(int rate, int channels, char *why, uint64_t cap);
AudioSink *sink_follow_new(AudioSinkOpen open, int rate, int channels, uint64_t retry_ns, char *why, uint64_t cap);
// Wraps inner: also writes the first max_frames frames to a WAV file at path (16-bit PCM). NULL when the file cannot
// be created (inner is kept by the caller then).
AudioSink *sink_capture_wrap(AudioSink *inner, const char *path, uint64_t max_frames);
void sink_close(AudioSink *s);

// The WAV file's 44-byte header for n frames (sink_capture.c), for the capture and its test.
void sink_wav_header(uint8_t out[44], int rate, int channels, uint64_t frames);
