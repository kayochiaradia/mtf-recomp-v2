// A sink that follows its device: unplugged, frozen, replaced or plugged in while the game runs.
// doc: docs/dev/reference/audio-sink.md#a-device-that-goes-away
#include <stdlib.h>

#include "base/log.h"
#include "dispatch.h"
#include "platform/platform.h"
#include "sink.h"

#define STALL_NS 1000000000ull   // frames queued and none played for this long: the device stopped

typedef struct {
    AudioSinkOpen open;
    uint64_t retry_ns;
    PlatThread *thread;
    PlatMutex lock;            // everything below; never held while a device opens or closes
    PlatCond wake;
    int stop;
    AudioSink *dev, *dead;     // the device in use (NULL: the clock runs), one that failed, for the thread to close
    AudioSink *clock;          // the null sink in use while there is no device
    uint64_t base, written;    // frames written before the sink in use, and in all
    uint64_t played, moved;    // the last count given, and when it last grew
} Follow;

static AudioSink *now(const Follow *f) { return f->dev ? f->dev : f->clock; }

// The next sink in use; the frames the last one had queued count as played (they are silence now), so the count the
// ADSP reads never goes back. Under the lock.
static void change(Follow *f, AudioSink *dev, AudioSink *clock) {
    f->dev = dev, f->clock = clock;
    f->base = f->written;
    f->moved = plat_now_ns();
}

static void fail(Follow *f, const char *why) {   // under the lock
    rt_log("audio: %s; the game runs on without sound until a device plays", why);
    f->dead = f->dev;
    change(f, NULL, sink_null_new(f->dev->rate, f->dev->channels));
    plat_cond_signal(&f->wake);
}

static int follow_write(void *self, const int16_t *frames, int n) {
    Follow *f = self;
    plat_mutex_lock(&f->lock);
    AudioSink *s = now(f);
    int k = s->ops->write(s->self, frames, n);
    if (!k && n && f->dev) {   // a device with 20 ms queued has room: it refused
        fail(f, "the output device took no sound");
        k = f->clock->ops->write(f->clock->self, frames, n);
    }
    f->written += (uint64_t)k;
    plat_mutex_unlock(&f->lock);
    return k;
}

static uint64_t follow_played(void *self) {
    Follow *f = self;
    plat_mutex_lock(&f->lock);
    AudioSink *s = now(f);
    uint64_t p = f->base + s->ops->played(s->self), t = plat_now_ns();
    if (p > f->played || p >= f->written) f->moved = t;
    else if (f->dev && t - f->moved > STALL_NS) {
        fail(f, "the output device played nothing for a second");
        p = f->base;
    }
    if (p > f->played) f->played = p;
    p = f->played;
    plat_mutex_unlock(&f->lock);
    return p;
}

// One look: closes what failed, and opens a device when there is none or the one in use is lost.
static void look(AudioSink *s) {
    Follow *f = s->self;
    plat_mutex_lock(&f->lock);
    AudioSink *dead = f->dead, *dev = f->dev;   // only this thread closes a device, so dev stays valid
    f->dead = NULL;
    plat_mutex_unlock(&f->lock);
    if (dead) sink_close(dead);
    if (dev && !(dev->ops->lost && dev->ops->lost(dev->self))) return;
    char why[256] = "";
    AudioSink *fresh = f->open(s->rate, s->channels, why, sizeof why);
    if (!fresh) return;   // the one in use goes on, or the clock does
    plat_mutex_lock(&f->lock);
    AudioSink *old = f->dev, *clock = f->clock;
    change(f, fresh, NULL);
    __atomic_store_n(&s->queue, fresh->queue, __ATOMIC_RELAXED);
    plat_mutex_unlock(&f->lock);
    sink_close(old);
    sink_close(clock);
    rt_log("audio: the sound plays on the default output device again");
}

static void follow_thread(void *self) {
    AudioSink *s = self;
    Follow *f = s->self;
    plat_mutex_lock(&f->lock);
    while (!f->stop) {
        plat_cond_wait_ns(&f->wake, &f->lock, f->retry_ns);
        if (f->stop) break;
        plat_mutex_unlock(&f->lock);
        look(s);
        plat_mutex_lock(&f->lock);
    }
    plat_mutex_unlock(&f->lock);
}

static void follow_close(void *self) {
    Follow *f = self;
    plat_mutex_lock(&f->lock);
    f->stop = 1;
    plat_cond_signal(&f->wake);
    plat_mutex_unlock(&f->lock);
    if (f->thread) plat_thread_join(f->thread);
    sink_close(f->dead);
    sink_close(f->dev);
    sink_close(f->clock);
    free(f);
}

static const AudioSinkOps FOLLOW_OPS = {"device", follow_write, follow_played, follow_close, NULL};

AudioSink *sink_follow_new(AudioSinkOpen open, int rate, int channels, uint64_t retry_ns, char *why, uint64_t cap) {
    AudioSink *s = calloc(1, sizeof *s);
    Follow *f = calloc(1, sizeof *f);
    if (!s || !f) rt_fatal("audio: no host memory for the output device");
    *f = (Follow){.open = open, .retry_ns = retry_ns, .lock = PLAT_MUTEX_INIT, .wake = PLAT_COND_INIT};
    f->dev = open(rate, channels, why, cap);
    if (!f->dev) f->clock = sink_null_new(rate, channels);
    f->moved = plat_now_ns();
    *s = (AudioSink){&FOLLOW_OPS, f, rate, channels, f->dev ? f->dev->queue : 0};
    f->thread = plat_thread_start(follow_thread, s, 0, "audio device");
    return s;
}
