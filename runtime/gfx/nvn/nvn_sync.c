// NVNsync: fences between the GPU's timeline and the CPU. doc: docs/dev/reference/frame-pipeline.md#syncs
//
// What the console does: a queue (nvnQueueFenceSync) or a command buffer (FenceSync) places the sync in the GPU's
// stream; it signals when the GPU passes it; nvnSyncWait blocks the CPU until then or the timeout.
// What we do: a fenced sync holds the back end's value for everything submitted up to and including its submission
// (one timeline for all queues); it signals when the back end completes that value. A FenceSync recorded in a
// command buffer takes the value of its whole submission: it signals no earlier than on the console, possibly later
// (docs/dev/reference/frame-pipeline.md#known-problems). A wait on a sync never fenced waits for another thread to
// fence it, as the console would; a run that never does ends at the watchdog with every thread's state.
#include <string.h>

#include "gfx_backend.h"
#include "nvn_stream.h"
#include "nvn_work.h"

static PlatMutex g_lock;   // the fenced/fence fields, and the waiters' condition
static PlatCond g_cond;

void nvn_sync_fence(NvnSync *s, uint64_t value) {
    plat_mutex_lock(&g_lock);
    s->fence = value, s->fenced = 1;
    plat_cond_broadcast(&g_cond);
    plat_mutex_unlock(&g_lock);
}

typedef struct { uint64_t serial; NvnSync *found; } Find;
static void find_one(void *rec, void *ctx) {
    Find *f = ctx;
    if (((NvnSync *)rec)->h.serial == f->serial) f->found = rec;
}
NvnSync *nvn_sync_by_serial(uint64_t serial) {
    Find f = {serial, NULL};
    nvn_obj_each(&nvn_fam_sync, find_one, &f);
    return f.found;
}

// NVNboolean nvnSyncInitialize(NVNsync *sync, NVNdevice *device)
NVN_HOST(nvnSyncInitialize) {
    void *g = arg_p(c, 0);
    if (nvn_obj_find(&nvn_fam_sync, g)) nvn_obj_free(&nvn_fam_sync, g, "nvnSyncInitialize");
    nvn_obj_new(&nvn_fam_sync, g);
    ret_x(c, 1);
}
NVN_HOST(nvnSyncFinalize) { nvn_obj_free(&nvn_fam_sync, arg_p(c, 0), "nvnSyncFinalize"); }
NVN_HOST(nvnSyncSetDebugLabel) { nvn_label(&nvn_sync_of(arg_p(c, 0), "nvnSyncSetDebugLabel")->h, arg_p(c, 1)); }

// void nvnQueueFenceSync(NVNqueue *queue, NVNsync *sync, NVNsyncCondition condition, int flags)
NVN_HOST(nvnQueueFenceSync) {
    NvnSync *s = nvn_sync_of(arg_p(c, 1), "nvnQueueFenceSync");
    s->condition = nvn_arg_i32(c, 2), s->flags = nvn_arg_i32(c, 3);
    nvn_work_lock();
    uint64_t v = gfx_backend()->fence();
    nvn_work_unlock();
    nvn_sync_fence(s, v);
}

// NVNboolean nvnQueueWaitSync(NVNqueue *queue, const NVNsync *sync): the GPU waits, not the CPU. One timeline runs
// everything in submission order, so a sync already fenced is passed; one fenced later by another queue is not
// waited for (the work after this call may run before it: known problem, noted on first sight).
NVN_HOST(nvnQueueWaitSync) {
    NvnSync *s = nvn_sync_of(arg_p(c, 1), "nvnQueueWaitSync");
    plat_mutex_lock(&g_lock);
    int fenced = s->fenced;
    plat_mutex_unlock(&g_lock);
    if (!fenced) nvn_note("nvnQueueWaitSync", "a queue waits for a sync not fenced yet (single timeline: not waited)");
    ret_x(c, 1);
}

// NVNsyncWaitResult nvnSyncWait(const NVNsync *sync, uint64_t timeout_ns)
NVN_HOST(nvnSyncWait) {
    NvnSync *s = nvn_sync_of(arg_p(c, 0), "nvnSyncWait");
    uint64_t timeout = arg_x(c, 1), start = plat_now_ns();
    const GfxBackend *b = gfx_backend();
    plat_mutex_lock(&g_lock);
    if (s->fenced && b->released() >= s->fence) {
        plat_mutex_unlock(&g_lock);
        ret_x(c, NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);
        return;
    }
    if (!timeout) {
        plat_mutex_unlock(&g_lock);
        ret_x(c, NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
        return;
    }
    NVN_WAIT_BEGIN();
    int result = NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
    for (;;) {
        uint64_t spent = plat_now_ns() - start;
        if (spent >= timeout) break;
        uint64_t left = timeout - spent;
        if (s->fenced) {
            uint64_t v = s->fence;
            plat_mutex_unlock(&g_lock);
            int ok = b->wait_released(v, left);
            plat_mutex_lock(&g_lock);
            if (ok) {
                result = NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED;
                break;
            }
        } else {
            plat_cond_wait_ns(&g_cond, &g_lock, left);
        }
    }
    plat_mutex_unlock(&g_lock);
    NVN_WAIT_END();
    if (result == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED) nvn_stream_waited();
    ret_x(c, (uint64_t)result);
}
