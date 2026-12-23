// The null sink: no device, the host clock plays the frames. doc: docs/dev/reference/audio-sink.md#null
#include <stdlib.h>

#include "base/log.h"
#include "dispatch.h"
#include "platform/platform.h"
#include "sink.h"

typedef struct { uint64_t t0, written, rate; } NullSink;

static int null_write(void *self, const int16_t *frames, int n) {
    (void)frames;
    ((NullSink *)self)->written += (uint64_t)n;
    return n;
}

// The frames the clock has played since the open, never more than were written: a writer that fell behind finds
// the clock waiting for it (t0 moves), so it is not asked to catch up in a burst.
static uint64_t null_played(void *self) {
    NullSink *s = self;
    uint64_t f = (plat_now_ns() - s->t0) * s->rate / 1000000000ull;
    if (f > s->written) {
        s->t0 += (f - s->written) * 1000000000ull / s->rate;
        f = s->written;
    }
    return f;
}

static void null_close(void *self) { free(self); }

static const AudioSinkOps NULL_OPS = {"null", null_write, null_played, null_close, NULL};

AudioSink *sink_null_new(int rate, int channels) {
    AudioSink *s = calloc(1, sizeof *s);
    NullSink *n = calloc(1, sizeof *n);
    if (!s || !n) rt_fatal("audio: no host memory for the null sink");
    *n = (NullSink){plat_now_ns(), 0, (uint64_t)rate};
    *s = (AudioSink){&NULL_OPS, n, rate, channels, 0};
    return s;
}

void sink_close(AudioSink *s) {
    if (!s) return;
    s->ops->close(s->self);
    free(s);
}
