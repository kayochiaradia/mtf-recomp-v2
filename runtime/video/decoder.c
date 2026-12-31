// The decoder service on the host: packets, the decoder's thread, output buffers, the submission-ready event.
// doc: docs/dev/reference/movies.md#the-decoder
//
// Threads: guest threads call in (ov_codec.c) and take the decoder's lock for a moment; each decoder's thread is a host
// thread that holds no virtual core (ARCHITECTURE.md section 6), decodes without the lock, and writes a picture into
// its buffer without the lock too (the buffer is out of the queue by then, so no guest call touches it).
#include "decoder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "image_pool.h"
#include "native_sync.h"
#include "platform/platform.h"

#define MAX_DECODERS 16

typedef struct { uint8_t *data; size_t size; int64_t time_us; int eos; } Packet;
typedef struct {
    int given, filled;
    uint32_t image, gen;
    VidProps props;
} Buffer;

struct VidDec {
    int used;
    uint32_t id;
    VideoCodec codec;
    uint32_t w, h;
    const VideoDecoderClass *cls;
    VideoDecoder *vd;
    KObject *event;
    PlatMutex lock;
    PlatCond cv;                 // the thread waits for packets and buffers; vdec_idle waits for the thread
    PlatThread *thread;
    int started, quit, reset;
    uint32_t epoch;              // a new stream (stop): the thread drops what belongs to the old one
    Packet *q;                   // the waiting packets, a ring of qcap entries that grows; qbytes their sizes' sum
    int qcap, qhead, qn, in_decode, held;
    size_t qbytes;
    Buffer buf[VDEC_BUFFERS];
    uint32_t gen[VDEC_BUFFERS];  // last generation handed out per index (monotonic across give)
    int fill[VDEC_BUFFERS];      // buffers given to fill, oldest first
    int fill_n;
    VidStats st;
    int logged_errors;
};

static PlatMutex g_table;
static VidDec g_dec[MAX_DECODERS];
static uint32_t g_next_id = 1;
static const VideoDecoderClass *g_class = &vdec_vpx_class;
static VidStats g_closed;
static int g_closed_n;

void vdec_set_class(const VideoDecoderClass *k) { g_class = k; }
const VideoDecoderClass *vdec_class(void) { return g_class; }

uint32_t vdec_id(const VidDec *d) { return d->id; }
int vdec_started(const VidDec *d) { return d->started; }

VidDec *vdec_by_id(uint32_t id) {
    VidDec *r = NULL;
    plat_mutex_lock(&g_table);
    for (int i = 0; i < MAX_DECODERS && !r; i++)
        if (g_dec[i].used && g_dec[i].id == id) r = &g_dec[i];
    plat_mutex_unlock(&g_table);
    return r;
}

static int pending(const VidDec *d) { return d->qn + d->in_decode + d->held; }

// Under d->lock: "room came back" after a packet left the waiting work.
static void room(VidDec *d) {
    if (pending(d) < VDEC_READY) kern_event_signal(d->event);
}

static Packet pop(VidDec *d) {
    Packet p = d->q[d->qhead];
    d->qhead = (d->qhead + 1) % d->qcap, d->qn--, d->qbytes -= p.size;
    return p;
}

static void drop_queue(VidDec *d) {
    while (d->qn) free(pop(d).data);
}

// Under d->lock: room for one more packet in the ring (doubled when full, the waiting packets kept in order).
static void grow(VidDec *d) {
    if (d->qn < d->qcap) return;
    int cap = d->qcap ? d->qcap * 2 : 16;
    Packet *q = malloc(sizeof *q * (size_t)cap);
    if (!q) rt_fatal("video: out of memory for a queue of %d packets", cap);
    for (int i = 0; i < d->qn; i++) q[i] = d->q[(d->qhead + i) % d->qcap];
    free(d->q);
    d->q = q, d->qcap = cap, d->qhead = 0;
}

// Under d->lock: waits for a buffer to fill. -1 when the stream ended meanwhile (stop, close).
static int take_buffer(VidDec *d, uint32_t epoch) {
    if (!d->fill_n) {
        d->st.waited++;
        plat_cond_broadcast(&d->cv);   // idle observers can now see the wait for a buffer
    }
    while (!d->quit && d->epoch == epoch && !d->fill_n) plat_cond_wait(&d->cv, &d->lock);
    if (d->quit || d->epoch != epoch) return -1;
    int b = d->fill[0];
    memmove(d->fill, d->fill + 1, sizeof(int) * (size_t)--d->fill_n);
    return b;
}

// Puts one output into a buffer: a picture (pic) or, for an end of stream that showed none, the flag alone. Called
// with d->lock held; returns with it held. 0 when the stream ended meanwhile.
static int output(VidDec *d, uint32_t epoch, const VdecPicture *pic, const Packet *p) {
    d->in_decode = 0, d->held = 1;
    int b = take_buffer(d, epoch);
    if (b < 0) {
        d->held = 0;
        return 0;
    }
    uint32_t image = d->buf[b].image, gen = d->buf[b].gen;
    d->held = 0, d->in_decode = 1;   // filling outside the lock is still work until props and sync are published
    plat_mutex_unlock(&d->lock);
    if (pic) {
        VidPool pool;
        uint32_t index;
        if (!vpool_find(image, &pool, &index))
            rt_fatal("video: decoder %u: buffer %d names native image %#x, which no image pool holds", d->id, b, image);
        vpool_write(&pool, index, pic);
    }
    plat_mutex_lock(&d->lock);
    if (d->buf[b].gen != gen) return 1;   // given again meanwhile (a release raced the fill): its new turn is queued
    uint16_t w = (uint16_t)(pic ? pic->w : d->w), h = (uint16_t)(pic ? pic->h : d->h);
    if (pic) d->w = pic->w, d->h = pic->h, d->st.pictures++;
    else d->st.eos_outputs++;
    d->buf[b].props = (VidProps){w, h, w, h, p->time_us * 1000, p->eos};
    d->buf[b].filled = 1;
    nsync_set(d->id, (uint32_t)b, gen, 1);
    return 1;
}

static void decode_thread(void *arg) {
    VidDec *d = arg;
    plat_mutex_lock(&d->lock);
    for (;;) {
        while (!d->quit && !d->qn) plat_cond_wait(&d->cv, &d->lock);
        if (d->quit) break;
        Packet p = pop(d);
        d->in_decode = 1;
        uint32_t epoch = d->epoch;
        int reset = d->reset;
        d->reset = 0;
        plat_mutex_unlock(&d->lock);

        if (reset) d->cls->reset(d->vd);
        char err[256] = "";
        uint64_t t0 = plat_now_ns();
        int ok = !p.size || d->cls->send(d->vd, p.data, p.size, err, sizeof err);
        uint64_t dt = plat_now_ns() - t0;
        free(p.data);

        plat_mutex_lock(&d->lock);
        d->st.packets++, d->st.decode_ns += dt;
        if (dt > d->st.decode_max_ns) d->st.decode_max_ns = dt;
        if (!ok) {
            d->st.errors++;
            if (!d->logged_errors++)
                rt_say("video: a part of this movie cannot be shown, its file may be damaged (decoder %u: %s)", d->id, err);
            else if (d->logged_errors <= 8) rt_log("video: decoder %u: a packet failed to decode: %s", d->id, err);
        }
        // libvpx without frame threading shows at most one picture a packet; the end-of-stream flag rides on the pictures
        // of the packet that carries it, or alone on an output of its own when that packet shows none.
        int shown = 0, alive = 1;
        VdecPicture pic;
        while (alive && d->epoch == epoch && ok && d->cls->receive(d->vd, &pic)) alive = output(d, epoch, &pic, &p), shown++;
        if (alive && d->epoch == epoch && p.eos && !shown) output(d, epoch, NULL, &p);
        d->in_decode = 0;
        if (d->epoch != epoch) d->reset = 1;   // stopped during the decode: the codec starts the next stream afresh
        room(d);
        plat_cond_broadcast(&d->cv);
    }
    plat_mutex_unlock(&d->lock);
}

VidDec *vdec_open(VideoCodec k, uint32_t w, uint32_t h, KObject *event, char *why, size_t cap) {
    const VideoDecoderClass *cls = g_class;
    if (!cls->available(k, why, cap)) return NULL;
    plat_mutex_lock(&g_table);
    VidDec *d = NULL;
    for (int i = 0; i < MAX_DECODERS && !d; i++)
        if (!g_dec[i].used) d = &g_dec[i];
    if (!d) {
        plat_mutex_unlock(&g_table);
        snprintf(why, cap, "more than %d decoders at once", MAX_DECODERS);
        return NULL;
    }
    memset(d, 0, sizeof *d);
    d->used = 1, d->id = g_next_id++;
    plat_mutex_unlock(&g_table);
    d->codec = k, d->w = w, d->h = h, d->cls = cls, d->event = event;
    d->vd = cls->open(k, vdec_threads_for(plat_cpu_count()), why, cap);
    if (!d->vd) {
        plat_mutex_lock(&g_table);
        d->used = 0;
        plat_mutex_unlock(&g_table);
        return NULL;
    }
    kern_obj_ref(event);
    char name[32];
    snprintf(name, sizeof name, "%s decoder %u", vcodec_name(k), d->id);
    d->thread = plat_thread_start(decode_thread, d, 1u << 20, name);
    if (!d->thread) rt_fatal("video: cannot start the thread of %s", name);
    rt_log("video: %s decoder %u (%ux%u) with %s on %d threads", vcodec_name(k), d->id, w, h, cls->name,
           vdec_threads_for(plat_cpu_count()));
    return d;
}

void vdec_close(VidDec *d) {
    plat_mutex_lock(&d->lock);
    d->quit = 1;
    plat_cond_broadcast(&d->cv);
    plat_mutex_unlock(&d->lock);
    plat_thread_join(d->thread);
    drop_queue(d);
    free(d->q), d->q = NULL, d->qcap = 0;
    d->cls->close(d->vd);
    nsync_forget(d->id);
    kern_obj_unref(d->event);
    const VidStats *s = &d->st;
    rt_log("video: %s decoder %u closed: %llu packets (%llu failed), %llu pictures, %llu end-of-stream outputs, "
           "%llu refusals, %llu pictures waited for a buffer, %llu waiting at most; decode %.2f ms a packet, %.2f ms the "
           "longest",
           vcodec_name(d->codec), d->id, (unsigned long long)s->packets, (unsigned long long)s->errors,
           (unsigned long long)s->pictures, (unsigned long long)s->eos_outputs, (unsigned long long)s->refused,
           (unsigned long long)s->waited, (unsigned long long)s->pending_max,
           s->packets ? (double)s->decode_ns / (double)s->packets / 1e6 : 0.0, (double)s->decode_max_ns / 1e6);
    plat_mutex_lock(&g_table);
    g_closed.packets += s->packets, g_closed.pictures += s->pictures, g_closed.refused += s->refused;
    g_closed.errors += s->errors, g_closed.waited += s->waited, g_closed.eos_outputs += s->eos_outputs;
    g_closed.decode_ns += s->decode_ns;
    if (s->decode_max_ns > g_closed.decode_max_ns) g_closed.decode_max_ns = s->decode_max_ns;
    g_closed_n++;
    d->used = 0;
    plat_mutex_unlock(&g_table);
}

void vdec_start(VidDec *d) {
    plat_mutex_lock(&d->lock);
    d->started = 1;
    kern_event_signal(d->event);
    plat_mutex_unlock(&d->lock);
}

void vdec_stop(VidDec *d) {
    plat_mutex_lock(&d->lock);
    d->started = 0;
    drop_queue(d);
    d->epoch++, d->reset = 1;
    plat_cond_broadcast(&d->cv);
    plat_mutex_unlock(&d->lock);
}

uint32_t vdec_submit(VidDec *d, const void *data, size_t size, int64_t time_us, int eos) {
    uint8_t *copy = NULL;
    if (size && !(copy = malloc(size))) rt_fatal("video: out of memory for a %zu-byte packet", size);
    if (size) memcpy(copy, data, size);
    plat_mutex_lock(&d->lock);
    // doc: docs/dev/reference/movies.md#the-input-queue
    // The game's movie library does not send a refused packet again (measured 2026-12-08: 548 refusals, 0 sent
    // again), and a VP9 stream with a packet missing fails to decode until its next key frame. So a packet is refused
    // only past VDEC_HOLD_BYTES of waiting input, and the end-of-stream packet (no bytes) never: refused, the game
    // waits for the movie's end for ever.
    if (size && d->qbytes + size > VDEC_HOLD_BYTES) {
        if (!d->st.refused++)
            rt_log("video: decoder %u: a packet refused (nn::codec 3603) with %zu bytes in %d packets waiting: the "
                   "game drops it, the picture breaks until the next key frame (movies.md#the-input-queue)",
                   d->id, d->qbytes, d->qn);
        plat_mutex_unlock(&d->lock);
        free(copy);
        return VDEC_RESULT_BUSY;
    }
    grow(d);
    d->q[(d->qhead + d->qn) % d->qcap] = (Packet){copy, size, time_us, eos};
    d->qn++, d->qbytes += size;
    if ((uint64_t)pending(d) > d->st.pending_max) d->st.pending_max = (uint64_t)pending(d);
    if (pending(d) < VDEC_READY) kern_event_signal(d->event);
    else kern_event_clear(d->event);
    plat_cond_broadcast(&d->cv);
    plat_mutex_unlock(&d->lock);
    return 0;
}

uint32_t vdec_give(VidDec *d, uint32_t index, uint32_t image) {
    if (index >= VDEC_BUFFERS) rt_fatal("video: decoder %u: buffer index %u", d->id, index);
    plat_mutex_lock(&d->lock);
    uint32_t gen = ++d->gen[index];
    d->buf[index] = (Buffer){.given = 1, .image = image, .gen = gen};
    int n = 0;
    for (int i = 0; i < d->fill_n; i++)
        if (d->fill[i] != (int)index) d->fill[n++] = d->fill[i];
    d->fill[n++] = (int)index;
    d->fill_n = n;
    nsync_set(d->id, index, gen, 0);
    plat_cond_broadcast(&d->cv);
    plat_mutex_unlock(&d->lock);
    return gen;
}

int vdec_props(VidDec *d, uint32_t index, VidProps *out) {
    if (index >= VDEC_BUFFERS) return 0;
    plat_mutex_lock(&d->lock);
    int r = d->buf[index].given && d->buf[index].filled;
    if (r) *out = d->buf[index].props;
    plat_mutex_unlock(&d->lock);
    return r;
}

int vdec_pending(VidDec *d) {
    plat_mutex_lock(&d->lock);
    int n = pending(d);
    plat_mutex_unlock(&d->lock);
    return n;
}

// doc: docs/dev/reference/movies.md#the-decoder
int vdec_idle(VidDec *d, uint64_t timeout_ns) {
    uint64_t end = plat_now_ns() + timeout_ns;
    plat_mutex_lock(&d->lock);
    while (pending(d) && !(d->held && !d->fill_n)) {
        uint64_t now = plat_now_ns();
        if (now >= end) {
            plat_mutex_unlock(&d->lock);
            return 0;
        }
        plat_cond_wait_ns(&d->cv, &d->lock, end - now);
    }
    plat_mutex_unlock(&d->lock);
    return 1;
}

void vdec_stats(const VidDec *d, VidStats *out) {
    plat_mutex_lock((PlatMutex *)&d->lock);
    *out = d->st;
    plat_mutex_unlock((PlatMutex *)&d->lock);
}

void vdec_report(void) {
    plat_mutex_lock(&g_table);
    int open = 0;
    for (int i = 0; i < MAX_DECODERS; i++) open += g_dec[i].used;
    VidStats t = g_closed;
    int closed = g_closed_n;
    plat_mutex_unlock(&g_table);
    rt_log("report: video: %d decoders closed (%llu packets, %llu pictures, %llu refusals, %llu failed, %.2f ms a "
           "packet, %.2f ms the longest), %d open",
           closed, (unsigned long long)t.packets, (unsigned long long)t.pictures, (unsigned long long)t.refused,
           (unsigned long long)t.errors, t.packets ? (double)t.decode_ns / (double)t.packets / 1e6 : 0.0,
           (double)t.decode_max_ns / 1e6, open);
    for (int i = 0; i < MAX_DECODERS; i++) {
        VidDec *d = &g_dec[i];
        if (!d->used) continue;
        VidStats s;
        vdec_stats(d, &s);
        rt_log("report: video: %s decoder %u open: %llu packets, %llu pictures, %llu refusals, %llu waited, %.2f ms a "
               "packet, %.2f ms the longest, %d waiting now",
               vcodec_name(d->codec), d->id, (unsigned long long)s.packets, (unsigned long long)s.pictures,
               (unsigned long long)s.refused, (unsigned long long)s.waited,
               s.packets ? (double)s.decode_ns / (double)s.packets / 1e6 : 0.0, (double)s.decode_max_ns / 1e6,
               vdec_pending(d));
    }
}
