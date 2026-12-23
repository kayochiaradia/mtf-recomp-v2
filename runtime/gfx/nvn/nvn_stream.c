// The bytes of finished recordings, held by count instead of copied. doc: docs/dev/reference/frame-pipeline.md#the-copies-of-a-recording
//
// A recording's records are written by one command buffer, into a block only that buffer has. EndRecording either
// copies them out or gives the block itself to the recording and lets the buffer take another. From then on nobody
// writes them: the handle holds the recording until its control memory is added again, a submission holds it while it
// runs, and a back end that reads later holds it until it is done (gfx_stream_keep). The block is used again only when
// the last of them let go, so a queued reader sees the bytes that were submitted whatever the game does meanwhile.
// Adapted from totk-pc-recomp runtime/nvn_api_cmd.c @ 8b06f0cc and 6d4ccf92 (MIT, THIRD_PARTY_NOTICES.md): holders
// counted per recording, the block handed over from 32 KiB when at least half full, the blocks kept, the check mode.
// Its calls by reference are not taken (the doc says why).
#include "nvn_stream.h"

#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "gfx_backend.h"
#include "nvn_work.h"

static int g_mode = -1;

int nvn_share_mode(void) {
    int m = __atomic_load_n(&g_mode, __ATOMIC_RELAXED);
    if (m < 0) __atomic_store_n(&g_mode, m = (int)cfg_int("nvn-share"), __ATOMIC_RELAXED);
    return m;
}

int nvn_share_set(int mode) {
    int was = nvn_share_mode();
    __atomic_store_n(&g_mode, mode, __ATOMIC_RELAXED);
    return was;
}

static NvnStreamCounts g_n;   // the submission's fields under the work lock, the others atomic
static uint64_t g_kept;
#define ADD(field, v) __atomic_add_fetch(&g_n.field, (v), __ATOMIC_RELAXED)

// ---- blocks
enum { HAND_MIN = 32 << 10, HAND_MAX = 4 << 20, KEPT = 64, KEPT_BYTES = 32 << 20 };
static PlatMutex g_block_lock;   // innermost
static struct { uint8_t *p; uint64_t cap; } g_blocks[KEPT];
static uint32_t g_nblocks;
static uint64_t g_block_bytes;

int nvn_block_fits(uint64_t bytes, uint64_t cap) { return bytes >= HAND_MIN && cap <= HAND_MAX && bytes >= cap / 2; }

uint64_t nvn_block_tight(uint64_t bytes, uint64_t cap) {
    if (bytes < HAND_MIN || cap > HAND_MAX || bytes >= cap / 2) return 0;
    while (cap / 2 >= bytes) cap /= 2;
    return cap;
}

uint8_t *nvn_block_take(uint64_t cap) {
    uint8_t *p = NULL;
    if (cap >= HAND_MIN && cap <= HAND_MAX) {
        plat_mutex_lock(&g_block_lock);
        for (uint32_t i = g_nblocks; i-- > 0 && !p;)   // the last given first: its memory is the warmest
            if (g_blocks[i].cap == cap) p = g_blocks[i].p, g_blocks[i] = g_blocks[--g_nblocks], g_block_bytes -= cap;
        plat_mutex_unlock(&g_block_lock);
        if (p) ADD(blocks_kept, 1);
        else ADD(blocks_new, 1);
    }
    if (!p && !(p = malloc(cap))) rt_fatal("nvn: out of host memory for %llu bytes of records", (unsigned long long)cap);
    return p;
}

void nvn_block_give(uint8_t *p, uint64_t cap) {
    if (p && cap >= HAND_MIN && cap <= HAND_MAX) {
        plat_mutex_lock(&g_block_lock);
        if (g_nblocks < KEPT && g_block_bytes + cap <= KEPT_BYTES) {
            g_blocks[g_nblocks].p = p, g_blocks[g_nblocks++].cap = cap, g_block_bytes += cap;
            p = NULL;
        }
        plat_mutex_unlock(&g_block_lock);
    }
    free(p);
}

// ---- recordings
NvnRec *nvn_rec_make(uint8_t *ops, uint64_t cap, uint64_t bytes, uint32_t count) {
    NvnRec *r = calloc(1, sizeof *r);
    if (!r) rt_fatal("nvn: out of host memory for a recording");
    r->ops = ops, r->cap = cap, r->bytes = bytes, r->count = count, r->refs = 1;
    return r;
}

void nvn_rec_hold(NvnRec *r) { __atomic_add_fetch(&r->refs, 1, __ATOMIC_RELAXED); }

void nvn_rec_drop(NvnRec *r) {
    if (__atomic_sub_fetch(&r->refs, 1, __ATOMIC_ACQ_REL)) return;
    if (r->cap) nvn_block_give(r->ops, r->cap);
    else free(r->ops);
    free(r->check);
    free(r);
}

// ---- mode 2: a copy made at the first submission, compared when the recording is submitted again, when the back end
// has read it and when it lets go
static void compare(const NvnRec *r, const char *when) {
    const uint8_t *copy = __atomic_load_n(&r->check, __ATOMIC_ACQUIRE);
    if (!copy) return;
    ADD(checks, 1);
    if (!memcmp(copy, r->ops, r->bytes)) return;
    uint64_t at = 0;
    while (copy[at] == r->ops[at]) at++;
    if (ADD(changed, 1) <= 8)
        rt_say("nvn: nvn-share 2: a submitted recording changed (%s): byte %llu of %llu, serial %llu", when,
               (unsigned long long)at, (unsigned long long)r->bytes, (unsigned long long)r->serial);
}

void nvn_rec_watch(NvnRec *r) {
    if (r->check) {
        compare(r, "submitted again");
        return;
    }
    uint8_t *copy = malloc(r->bytes);
    if (!copy) return;   // not watched
    memcpy(copy, r->ops, r->bytes);
    __atomic_store_n(&r->check, copy, __ATOMIC_RELEASE);
}

void gfx_stream_keep(NvnRec *owner) {
    nvn_rec_hold(owner);
    __atomic_add_fetch(&g_kept, 1, __ATOMIC_RELAXED);
}
void gfx_stream_check(const NvnRec *owner, const char *when) { compare(owner, when); }
void gfx_stream_drop(NvnRec *owner) {
    compare(owner, "let go");
    nvn_rec_drop(owner);
}

// ---- counting
uint64_t nvn_stream_kept(void) { return __atomic_load_n(&g_kept, __ATOMIC_RELAXED); }

void nvn_stream_ended(uint64_t copied, uint64_t handed, uint64_t calls, uint64_t called) {
    ADD(ended, 1);
    if (copied) ADD(end_copied, copied);
    if (handed) ADD(end_handed, handed);
    if (calls) ADD(calls, calls), ADD(called, called);
}

static uint64_t g_wait_end;   // when the game's last wait for a sync ended; 0 once a large submission followed it
void nvn_stream_waited(void) { __atomic_store_n(&g_wait_end, plat_now_ns(), __ATOMIC_RELAXED); }

void nvn_stream_submitted(const NvnSubmitted *s) {
    uint64_t ns = plat_now_ns() - s->start;
    g_n.submits++, g_n.bytes += s->bytes, g_n.ns += ns, g_n.lock_ns += s->locked - s->start, g_n.joined += s->joined;
    if (ns > g_n.max_ns) g_n.max_ns = ns;
    if (!s->kept) g_n.left += s->bytes;
    if (s->bytes < NVN_BIG) return;
    g_n.big++, g_n.big_bytes += s->bytes, g_n.big_ns += ns;
    uint64_t waited = __atomic_exchange_n(&g_wait_end, 0, __ATOMIC_RELAXED);
    if (waited && waited < s->start) g_n.waited++, g_n.waited_ns += s->start - waited;
}

void nvn_stream_counts(NvnStreamCounts *out) {   // counts, not a snapshot: other threads may still add
    uint64_t *to = (uint64_t *)out, *from = (uint64_t *)&g_n;
    for (size_t i = 0; i < sizeof g_n / sizeof *from; i++) to[i] = __atomic_load_n(&from[i], __ATOMIC_RELAXED);
}

void nvn_stream_report(void) {
    NvnStreamCounts n;
    nvn_stream_counts(&n);
    double frames = nvn_window_frames() ? (double)nvn_window_frames() : 1.0, kib = 1024.0 * frames;
    rt_log("nvn: a frame, nvnQueueSubmitCommands: %.2f calls, %.1f KiB of records, %.4f ms (%.4f of them waiting for its "
           "lock; longest %.3f ms); copied %.1f KiB there, %.1f KiB left for the back end to copy (nvn-share %d)",
           (double)n.submits / frames, (double)n.bytes / kib, n.ns / 1e6 / frames, n.lock_ns / 1e6 / frames,
           n.max_ns / 1e6, (double)n.joined / kib, (double)n.left / kib, nvn_share_mode());
    if (n.big)
        rt_log("nvn: %llu submissions of %u KiB or more: %.1f KiB and %.4f ms each; %llu came after a wait of the "
               "game, %.4f ms from its end on average", (unsigned long long)n.big, NVN_BIG >> 10,
               (double)n.big_bytes / 1024.0 / (double)n.big, n.big_ns / 1e6 / (double)n.big,
               (unsigned long long)n.waited, n.waited ? n.waited_ns / 1e6 / (double)n.waited : 0.0);
    rt_log("nvn: a frame, recordings: %.1f ended, %.1f KiB copied out and %.1f KiB handed over; %.0f calls copied "
           "%.1f KiB into their callers; blocks: %llu used again, %llu new", (double)n.ended / frames,
           (double)n.end_copied / kib, (double)n.end_handed / kib, (double)n.calls / frames, (double)n.called / kib,
           (unsigned long long)n.blocks_kept, (unsigned long long)n.blocks_new);
    if (n.checks || n.changed)
        rt_log("nvn: nvn-share 2: %llu comparisons of submitted recordings, %llu changed", (unsigned long long)n.checks,
               (unsigned long long)n.changed);
}
