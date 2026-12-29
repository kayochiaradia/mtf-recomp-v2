// NVNqueue: submitting recorded commands, finishing, presenting. doc: docs/dev/reference/frame-pipeline.md#queues
//
// What the console does: SubmitCommands appends the handles to the queue's GPU stream; Flush sends it to the GPU;
// Finish waits until the GPU is done; PresentTexture queues the texture for the display after the work before it.
// What we do: a submission is resolved (deferred arrays read now, nvn_cmd.h) and handed to the back end at once, in
// order, under one lock; Flush has nothing left to send; Finish waits for the back end's value of everything
// submitted. The queue's memory (the builder's sizes, nvnQueueBuilderGetQueueMemorySize: the driver's own code) is
// the game's and stays unused.
#include <stdlib.h>
#include <string.h>

#include "base/draw_skip.h"
#include "base/frame_parts.h"
#include "gfx_backend.h"
#include "nvn_cmdbuf.h"
#include "nvn_ids.h"
#include "nvn_stream.h"
#include "nvn_work.h"

struct NvnQueue {
    NvnHead h;
    uint64_t device;
    int32_t flags, priority;
    uint64_t submits, records, bytes;   // what the game submitted
};

FAMILY_DEFINE(nvn_fam_queue, "queue", 0x55514e4eu, 0, NvnQueue);

static PlatMutex g_work;
void nvn_work_lock(void) { plat_mutex_lock(&g_work); }
void nvn_work_unlock(void) { plat_mutex_unlock(&g_work); }

static NvnQueue *queue_of(const void *g, const char *proc) { return nvn_obj_get(&nvn_fam_queue, g, proc); }

// NVNboolean nvnQueueInitialize(NVNqueue *queue, const NVNqueueBuilder *builder). The builder (the driver's layout):
// +8 device, +0x20 flags, +0x44 priority.
NVN_HOST(nvnQueueInitialize) {
    void *g = arg_p(c, 0);
    const uint8_t *b = arg_p(c, 1);
    if (nvn_obj_find(&nvn_fam_queue, g)) nvn_fail("nvnQueueInitialize", "the queue is initialized already");
    NvnQueue *q = nvn_obj_new(&nvn_fam_queue, g);
    memcpy(&q->device, b + 8, 8), memcpy(&q->flags, b + 0x20, 4), memcpy(&q->priority, b + 0x44, 4);
    nvn_device_of((const void *)(uintptr_t)q->device, "nvnQueueInitialize");
    rt_log("nvn: queue initialized, flags %#x priority %d", (unsigned)q->flags, q->priority);
    ret_x(c, 1);
}

NVN_HOST(nvnQueueFinalize) { nvn_obj_free(&nvn_fam_queue, arg_p(c, 0), "nvnQueueFinalize"); }
NVN_HOST(nvnQueueSetDebugLabel) { nvn_label(&queue_of(arg_p(c, 0), "nvnQueueSetDebugLabel")->h, arg_p(c, 1)); }

// NVNqueueGetErrorResult nvnQueueGetError(NVNqueue *queue, NVNqueueErrorInfo *info): no GPU, no GPU error.
NVN_HOST(nvnQueueGetError) {
    queue_of(arg_p(c, 0), "nvnQueueGetError");
    ret_x(c, NVN_QUEUE_GET_ERROR_RESULT_GPU_NO_ERROR);
}

// ---- resolving a submission: deferred arrays become inline arrays read now
typedef struct { uint8_t *p; uint64_t len, cap; uint32_t count; } Buf;

static uint64_t *buf_grow(Buf *b, uint64_t words) {
    uint64_t need = b->len + words * 8;
    if (need > b->cap) {
        uint64_t cap = b->cap ? b->cap : NVN_BLOCK_MIN;
        while (cap < need) cap *= 2;
        if (!b->p) b->p = nvn_block_take(cap);
        else if (!(b->p = realloc(b->p, cap))) rt_fatal("nvn: out of host memory for a submission");
        b->cap = cap;
    }
    uint64_t *w = (uint64_t *)(b->p + b->len);
    b->len = need;
    return w;
}

static void resolve_op(Buf *b, const NvnOp *op) {
    NvnArg a[16];
    int n = nvn_cmd_decode(op, a, 16);
    if (n < 0) rt_fatal("nvn: a recorded %s does not decode", nvn_cmd_name(op->proc));
    uint64_t at = b->len;
    buf_grow(b, 1);
    for (int i = 0; i < n; i++) {
        if (a[i].kind != 'd') {
            const uint64_t *end = i + 1 < n ? a[i + 1].w : (const uint64_t *)op + op->words;
            uint64_t words = (uint64_t)(end - a[i].w);
            memcpy(buf_grow(b, words), a[i].w, words * 8);
            continue;
        }
        const void *src = (const void *)(uintptr_t)a[i].w[0];
        uint64_t bytes = (uint64_t)a[i].elem * a[i].count;
        if (bytes && !src) rt_fatal("nvn: %s: deferred array of %u at NULL", nvn_cmd_name(op->proc), a[i].count);
        uint64_t *w = buf_grow(b, (bytes + 7) / 8);
        if (bytes % 8) w[bytes / 8] = 0;   // only the last word can have padding
        if (bytes) memcpy(w, src, bytes);
    }
    NvnOp *h = (NvnOp *)(b->p + at);
    uint64_t words = (b->len - at) / 8;
    if (words > 0xFFFF) rt_fatal("nvn: %s resolves to %llu words", nvn_cmd_name(op->proc), (unsigned long long)words);
    h->proc = op->proc, h->words = (uint16_t)words, h->flags = op->flags | NVN_OP_RESOLVED;
    b->count++;
}

static void resolve(Buf *b, const NvnRec *r) {
    if (!r->bytes) return;
    if (!(r->pending & NVN_REC_DEFERRED)) {
        memcpy(buf_grow(b, r->bytes / 8), r->ops, r->bytes);
        b->count += r->count;
        return;
    }
    const uint8_t *p = r->ops, *end = r->ops + r->bytes;
    while (p < end) {
        const NvnOp *op = (const NvnOp *)p;
        if (!op->words) rt_fatal("nvn: an empty record in a recording");
        if (!(op->flags & NVN_OP_RESOLVED)) {
            resolve_op(b, op);
        } else {
            memcpy(buf_grow(b, op->words), op, op->words * 8u);
            b->count++;
        }
        p += op->words * 8u;
    }
}

// The syncs a submission fences (CommandBufferFenceSync) get the value of the whole submission.
static void fence_syncs(const NvnStream *s, uint64_t value) {
    for (const uint8_t *p = s->ops, *end = s->ops + s->bytes; p < end;) {
        const NvnOp *op = (const NvnOp *)p;
        if (op->proc == NVN_ID_nvnCommandBufferFenceSync) {
            NvnSync *y = nvn_sync_by_serial(NVN_OP_WORDS(op)[0]);
            if (y) nvn_sync_fence(y, value);
        }
        p += op->words * 8u;
    }
}

// void nvnQueueSubmitCommands(NVNqueue *queue, int count, const NVNcommandHandle *handles)
NVN_HOST(nvnQueueSubmitCommands) {
    static Buf kept;   // nvn-share 0: one buffer for every submission, under the work lock
    uint64_t start = plat_now_ns();
    NvnQueue *q = queue_of(arg_p(c, 0), "nvnQueueSubmitCommands");
    int n = nvn_arg_i32(c, 1);
    const uint64_t *h = arg_p(c, 2);
    if (n < 0 || (n && !h)) nvn_fail("nvnQueueSubmitCommands", "%d handles at %p", n, (const void *)h);
    nvn_work_lock();
    uint64_t locked = plat_now_ns();
    int share = nvn_share_mode();
    Buf b = share ? (Buf){0} : kept;
    b.len = 0, b.count = 0;
    uint32_t pending = 0;
    NvnRec *whole = NULL;   // the submission's records in one recording, held here until the end
    if (share && n > 1) {   // the joined records' block at its size at once; only deferred arrays can make it grow
        uint64_t total = 0;
        for (int i = 0; i < n; i++) total += nvn_rec_of(h[i], "nvnQueueSubmitCommands")->bytes;
        buf_grow(&b, total / 8), b.len = 0;
    }
    // The step it belongs to: the back end may leave out of a step without a picture what the next one draws again.
    // doc: docs/dev/reference/frame-pipeline.md#light-replay
    GfxSubmit s = {.queue = q->h.serial, .step = draw_skip_step(), .no_picture = draw_skip_now() != 0};
    for (int i = 0; i < n; i++) {
        NvnRec *r = nvn_rec_take(h[i], "nvnQueueSubmitCommands");
        pending |= r->pending;
        // The large court submission is a single handle: its own bytes go to the back end.
        // doc: docs/dev/reference/frame-pipeline.md#queues
        if (n == 1 && r->bytes && !(r->pending & NVN_REC_DEFERRED)) whole = r;
        else resolve(&b, r), nvn_rec_drop(r);
    }
    uint64_t joined = b.len;
    if (!share) kept = b;
    else if (b.len) whole = nvn_rec_make(b.p, b.cap, b.len, b.count);   // a block of its own: lent like a recording
    s.s = whole ? (NvnStream){whole->ops, whole->bytes, whole->count} : (NvnStream){b.p, b.len, b.count};
    if (share && whole) {
        if (share == 2) nvn_rec_watch(whole);
        s.owner = whole;
    }
    const GfxBackend *be = gfx_backend();
    uint64_t keeps = nvn_stream_kept();
    uint64_t entered = frame_parts_enter();
    be->submit(&s);
    frame_parts_leave(entered);
    int held = nvn_stream_kept() != keeps;
    if (pending & NVN_REC_FENCE) fence_syncs(&s.s, be->fence());
    q->submits++, q->records += s.s.count, q->bytes += s.s.bytes;
    uint64_t bytes = s.s.bytes;
    if (whole) nvn_rec_drop(whole);   // s.s is gone with it unless the back end kept it
    nvn_stream_submitted(&(NvnSubmitted){start, locked, bytes, joined, held});
    nvn_work_unlock();
}

NVN_HOST(nvnQueueFlush) { queue_of(arg_p(c, 0), "nvnQueueFlush"); }

NVN_HOST(nvnQueueFinish) {
    queue_of(arg_p(c, 0), "nvnQueueFinish");
    nvn_work_lock();
    const GfxBackend *be = gfx_backend();
    uint64_t v = be->fence();
    nvn_work_unlock();
    NVN_WAIT_BEGIN();
    be->wait(v, ~0ull);
    NVN_WAIT_END();
}

// void nvnQueuePresentTexture(NVNqueue *queue, NVNwindow *window, int textureIndex)
NVN_HOST(nvnQueuePresentTexture) {
    NvnQueue *q = queue_of(arg_p(c, 0), "nvnQueuePresentTexture");
    nvn_work_lock();
    uint64_t when = nvn_window_present(q->h.serial, arg_p(c, 1), nvn_arg_i32(c, 2));
    nvn_work_unlock();
    nvn_present_done(nvn_window_frames(), when);
}

// Memory the queue used (the driver counts its GPU stream): the bytes of what was submitted.
NVN_HOST(nvnQueueGetTotalCommandMemoryUsed) { ret_x(c, queue_of(arg_p(c, 0), "GetTotalCommandMemoryUsed")->bytes); }
NVN_HOST(nvnQueueGetTotalControlMemoryUsed) { ret_x(c, queue_of(arg_p(c, 0), "GetTotalControlMemoryUsed")->submits * 16); }
NVN_HOST(nvnQueueGetTotalComputeMemoryUsed) { queue_of(arg_p(c, 0), "GetTotalComputeMemoryUsed"); ret_x(c, 0); }
NVN_HOST(nvnQueueResetMemoryUsageCounts) {
    NvnQueue *q = queue_of(arg_p(c, 0), "nvnQueueResetMemoryUsageCounts");
    q->bytes = 0, q->submits = 0;
}
