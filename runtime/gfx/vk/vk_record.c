// The recorder thread. One producer (the replay thread, between vk_record_begin and vk_record_end) and one consumer
// share a ring of 64-bit words. A packet is a header word (the command, its length in words) and the call's arguments;
// arrays follow the arguments and their pointers point into the packet, so the driver is given the payload as it is.
// doc: docs/dev/reference/vk-backend.md#the-recorder-thread
//
// Adapted from mkw-recomp runtime/gfx/vk/device/vk_rec.c and vk_rec_cmds.c @ c6628612 (MIT, Copyright (c) 2026
// Adrià): the ring, the packets with their arrays inside, the drain before a buffer ends, and the store fence before
// the tail. Its design follows LAS Recomp's runtime/nvn/vulkan/record.c (MIT, Copyright (c) 2026 Peiikai). Ours: the
// entry points are replaced in the loader's table, so no caller changes and a command without a packet does not
// compile; packets are published in groups.
#include <string.h>

#include "base/cfg.h"
#include "vk_int.h"
#include "vk_record.h"

enum { RING = 1 << 19, PACKET_MAX = RING / 8 };   // words
// Words waiting before they are published, and the same on a PC with few logical processors: there the recorder is
// mostly asleep when a group goes out, so each costs a wake-up (after totk-pc-recomp's vk_rec.c, MIT).
enum { PUBLISH = 64, PUBLISH_FEW = 8192, FEW_CPUS = 6 };

static struct {
#define G(f)
#define I(f)
#define D(f)
#define EI(f)
#define ED(f)
#define C(f) PFN_##f f;
#define EC(f) PFN_##f f;
#include "vk_fns.inc"
#undef G
#undef I
#undef D
#undef EI
#undef ED
} real;

static uint64_t ring[RING];
static _Alignas(64) uint64_t head;      // words the producer published
static _Alignas(64) uint64_t tail;      // words the recorder is done with
static _Alignas(64) VkCommandBuffer owned;   // the buffer whose calls are queued; other threads only compare it
static VkCommandBuffer target;          // the buffer the queued calls go to; written while the recorder is idle
static uint64_t put, seen_tail;         // producer: words written; the tail it last read
static uint64_t calls, drains, drain_ns, full, wakes;   // producer: the run's counts
static uint64_t publish_every = PUBLISH;
static int compact;                     // --vk-record-compact, read when the thread starts
static uint64_t compact_sets, compact_wrong;
static struct { _Alignas(64) uint32_t poll_us; uint64_t sleeps; } own;   // the recorder's: a line of its own
static PlatThread *thread;
static PlatMutex lock;                  // sleeping, live and stop with their condition
static PlatCond wake;
static int sleeping, live, stop;

// ---- the producer

static void wake_up(void) {
    if (!__atomic_load_n(&sleeping, __ATOMIC_SEQ_CST)) return;
    plat_mutex_lock(&lock);
    plat_cond_signal(&wake);
    plat_mutex_unlock(&lock);
    wakes++;
}

static void publish(void) {
    if (__atomic_load_n(&head, __ATOMIC_RELAXED) == put) return;
    __atomic_store_n(&head, put, __ATOMIC_SEQ_CST);
    wake_up();
}

static void wait_tail(uint64_t least) {
    for (uint32_t i = 0; (seen_tail = __atomic_load_n(&tail, __ATOMIC_ACQUIRE)) < least; i++)
        if (i < 20000) __builtin_ia32_pause();
        else plat_yield();
}

static void drain(void) {
    publish();
    if (__atomic_load_n(&tail, __ATOMIC_ACQUIRE) == put) return;
    uint64_t t0 = plat_now_ns();
    wait_tail(put);
    drains++, drain_ns += plat_now_ns() - t0;
}

// Whether the call is queued. A packet too large for the ring is not: what is queued is made first, then the call.
static int queued(VkCommandBuffer cb, size_t bytes) {
    if (cb != __atomic_load_n(&owned, __ATOMIC_RELAXED)) return 0;
    if (bytes / 8 + 2 <= PACKET_MAX) return 1;
    drain();
    return 0;
}

static void reserve(uint64_t words) {
    if (put + words - seen_tail <= RING) return;
    if (put + words - (seen_tail = __atomic_load_n(&tail, __ATOMIC_ACQUIRE)) <= RING) return;
    full++;
    publish();
    wait_tail(put + words - RING);
}

static void *packet(uint32_t op, size_t bytes) {
    uint64_t n = 1 + (bytes + 7) / 8, at = put % RING;
    if (at + n > RING) {   // a packet does not wrap: the rest of the ring is skipped (op 0)
        reserve(RING - at);
        ring[at] = (RING - at) << 32;
        put += RING - at, at = 0;
    }
    reserve(n);
    ring[at] = op | n << 32;
    put += n, calls++;
    return &ring[at + 1];
}

static void packed(void) {
    if (put - __atomic_load_n(&head, __ATOMIC_RELAXED) >= publish_every) publish();
}

#define A8(bytes) (((size_t)(bytes) + 7) & ~(size_t)7)
static void *tail_copy(uint8_t **at, const void *from, size_t bytes) {
    if (!from || !bytes) return NULL;
    void *to = *at;
    memcpy(to, from, bytes);
    *at += A8(bytes);
    return to;
}

// ---- commands without arrays: put_X queues the arguments, run_X makes the call

enum {
    OP_SKIP,
#define G(f)
#define I(f)
#define D(f)
#define EI(f)
#define ED(f)
#define C(f) OP_##f,
#define EC(f) OP_##f,
#include "vk_fns.inc"
#undef G
#undef I
#undef D
#undef EI
#undef ED
    OP_COUNT
};

#define FIXED(f, PARAMS, ARGS, FIELDS, INIT, RUN)                                                                      \
    typedef struct { FIELDS } P_##f;                                                                                   \
    static VKAPI_ATTR void VKAPI_CALL put_##f PARAMS {                                                                 \
        if (!queued(cb, sizeof(P_##f))) { real.f ARGS; return; }                                                       \
        *(P_##f *)packet(OP_##f, sizeof(P_##f)) = (P_##f)INIT;                                                         \
        packed();                                                                                                      \
    }                                                                                                                  \
    static void run_##f(VkCommandBuffer cb, void *v) { P_##f *p = v; (void)p; real.f RUN; }
#define P(...) (__VA_ARGS__)
#define B(...) {__VA_ARGS__}
#define F1(f, T, a) FIXED(f, P(VkCommandBuffer cb, T a), P(cb, a), T a;, B(a), P(cb, p->a))
#define F2(f, T, a, U, b) FIXED(f, P(VkCommandBuffer cb, T a, U b), P(cb, a, b), T a; U b;, B(a, b), P(cb, p->a, p->b))
#define F3(f, T, a, U, b, V, c)                                                                                        \
    FIXED(f, P(VkCommandBuffer cb, T a, U b, V c), P(cb, a, b, c), T a; U b; V c;, B(a, b, c), P(cb, p->a, p->b, p->c))
#define F4(f, T, a, U, b, V, c, W, d)                                                                                  \
    FIXED(f, P(VkCommandBuffer cb, T a, U b, V c, W d), P(cb, a, b, c, d), T a; U b; V c; W d;, B(a, b, c, d),         \
          P(cb, p->a, p->b, p->c, p->d))
#define F5(f, T, a, U, b, V, c, W, d, X, e)                                                                            \
    FIXED(f, P(VkCommandBuffer cb, T a, U b, V c, W d, X e), P(cb, a, b, c, d, e), T a; U b; V c; W d; X e;,           \
          B(a, b, c, d, e), P(cb, p->a, p->b, p->c, p->d, p->e))
#define F6(f, T, a, U, b, V, c, W, d, X, e, Y, g)                                                                      \
    FIXED(f, P(VkCommandBuffer cb, T a, U b, V c, W d, X e, Y g), P(cb, a, b, c, d, e, g),                             \
          T a; U b; V c; W d; X e; Y g;, B(a, b, c, d, e, g), P(cb, p->a, p->b, p->c, p->d, p->e, p->g))

FIXED(vkCmdEndRendering, P(VkCommandBuffer cb), P(cb), int none;, B(0), P(cb))
F3(vkCmdResetQueryPool, VkQueryPool, pool, uint32_t, first, uint32_t, n)
F3(vkCmdWriteTimestamp2, VkPipelineStageFlags2, stage, VkQueryPool, pool, uint32_t, query)
F2(vkCmdBindPipeline, VkPipelineBindPoint, point, VkPipeline, pipe)
F3(vkCmdBindIndexBuffer, VkBuffer, buf, VkDeviceSize, off, VkIndexType, type)
F4(vkCmdDraw, uint32_t, n, uint32_t, inst, uint32_t, first, uint32_t, first_inst)
F5(vkCmdDrawIndexed, uint32_t, n, uint32_t, inst, uint32_t, first, int32_t, vertex, uint32_t, first_inst)
F4(vkCmdDrawIndirect, VkBuffer, buf, VkDeviceSize, off, uint32_t, n, uint32_t, stride)
F4(vkCmdDrawIndexedIndirect, VkBuffer, buf, VkDeviceSize, off, uint32_t, n, uint32_t, stride)
F6(vkCmdDrawIndirectCount, VkBuffer, buf, VkDeviceSize, off, VkBuffer, count, VkDeviceSize, at, uint32_t, max,
   uint32_t, stride)
F6(vkCmdDrawIndexedIndirectCount, VkBuffer, buf, VkDeviceSize, off, VkBuffer, count, VkDeviceSize, at, uint32_t, max,
   uint32_t, stride)
F3(vkCmdDispatch, uint32_t, x, uint32_t, y, uint32_t, z)
F4(vkCmdFillBuffer, VkBuffer, buf, VkDeviceSize, off, VkDeviceSize, size, uint32_t, data)
F1(vkCmdSetLineWidth, float, width)
F3(vkCmdSetDepthBias, float, constant, float, clamp, float, slope)
F2(vkCmdSetDepthBounds, float, lo, float, hi)
F2(vkCmdSetStencilCompareMask, VkStencilFaceFlags, face, uint32_t, mask)
F2(vkCmdSetStencilWriteMask, VkStencilFaceFlags, face, uint32_t, mask)
F2(vkCmdSetStencilReference, VkStencilFaceFlags, face, uint32_t, ref)
F1(vkCmdSetCullMode, VkCullModeFlags, mode)
F1(vkCmdSetFrontFace, VkFrontFace, face)
F1(vkCmdSetPrimitiveTopology, VkPrimitiveTopology, topology)
F1(vkCmdSetDepthTestEnable, VkBool32, on)
F1(vkCmdSetDepthWriteEnable, VkBool32, on)
F1(vkCmdSetDepthCompareOp, VkCompareOp, op)
F1(vkCmdSetDepthBoundsTestEnable, VkBool32, on)
F1(vkCmdSetStencilTestEnable, VkBool32, on)
F5(vkCmdSetStencilOp, VkStencilFaceFlags, face, VkStencilOp, fail, VkStencilOp, pass, VkStencilOp, depth_fail,
   VkCompareOp, op)
F1(vkCmdSetRasterizerDiscardEnable, VkBool32, on)
F1(vkCmdSetDepthBiasEnable, VkBool32, on)
F1(vkCmdSetPrimitiveRestartEnable, VkBool32, on)

// ---- commands with one array at the end of the packet

#define ARRAY(f, T, PARAMS, ARGS, FIELDS, INIT, RUN)                                                                   \
    typedef struct { FIELDS const T *v; uint32_t n; } P_##f;                                                           \
    static VKAPI_ATTR void VKAPI_CALL put_##f PARAMS {                                                                 \
        size_t bytes = sizeof(P_##f) + sizeof(T) * (size_t)n;                                                          \
        if (!queued(cb, bytes)) { real.f ARGS; return; }                                                               \
        P_##f *p = packet(OP_##f, bytes);                                                                              \
        uint8_t *at = (uint8_t *)(p + 1);                                                                              \
        *p = (P_##f)INIT;                                                                                              \
        p->n = n, p->v = tail_copy(&at, v, sizeof(T) * (size_t)n);                                                     \
        packed();                                                                                                      \
    }                                                                                                                  \
    static void run_##f(VkCommandBuffer cb, void *w) { P_##f *p = w; real.f RUN; }

ARRAY(vkCmdSetViewport, VkViewport, P(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport *v),
      P(cb, first, n, v), uint32_t first;, B(.first = first), P(cb, p->first, p->n, p->v))
ARRAY(vkCmdSetScissor, VkRect2D, P(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D *v),
      P(cb, first, n, v), uint32_t first;, B(.first = first), P(cb, p->first, p->n, p->v))
ARRAY(vkCmdSetViewportWithCount, VkViewport, P(VkCommandBuffer cb, uint32_t n, const VkViewport *v), P(cb, n, v), ,
      B(0), P(cb, p->n, p->v))
ARRAY(vkCmdSetScissorWithCount, VkRect2D, P(VkCommandBuffer cb, uint32_t n, const VkRect2D *v), P(cb, n, v), ,
      B(0), P(cb, p->n, p->v))
ARRAY(vkCmdPushConstants, uint8_t,
      P(VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t off, uint32_t n, const void *v),
      P(cb, layout, stages, off, n, v), VkPipelineLayout layout; VkShaderStageFlags stages; uint32_t off;,
      B(.layout = layout, .stages = stages, .off = off), P(cb, p->layout, p->stages, p->off, p->n, p->v))
ARRAY(vkCmdCopyBuffer, VkBufferCopy, P(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *v),
      P(cb, s, d, n, v), VkBuffer s; VkBuffer d;, B(.s = s, .d = d), P(cb, p->s, p->d, p->n, p->v))
ARRAY(vkCmdCopyBufferToImage, VkBufferImageCopy,
      P(VkCommandBuffer cb, VkBuffer s, VkImage d, VkImageLayout l, uint32_t n, const VkBufferImageCopy *v),
      P(cb, s, d, l, n, v), VkBuffer s; VkImage d; VkImageLayout l;, B(.s = s, .d = d, .l = l),
      P(cb, p->s, p->d, p->l, p->n, p->v))
ARRAY(vkCmdCopyImageToBuffer, VkBufferImageCopy,
      P(VkCommandBuffer cb, VkImage s, VkImageLayout l, VkBuffer d, uint32_t n, const VkBufferImageCopy *v),
      P(cb, s, l, d, n, v), VkImage s; VkImageLayout l; VkBuffer d;, B(.s = s, .l = l, .d = d),
      P(cb, p->s, p->l, p->d, p->n, p->v))
ARRAY(vkCmdCopyImage, VkImageCopy,
      P(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *v),
      P(cb, s, sl, d, dl, n, v), VkImage s; VkImageLayout sl; VkImage d; VkImageLayout dl;,
      B(.s = s, .sl = sl, .d = d, .dl = dl), P(cb, p->s, p->sl, p->d, p->dl, p->n, p->v))
ARRAY(vkCmdBlitImage, VkImageBlit,
      P(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *v,
        VkFilter filter),
      P(cb, s, sl, d, dl, n, v, filter), VkImage s; VkImageLayout sl; VkImage d; VkImageLayout dl; VkFilter filter;,
      B(.s = s, .sl = sl, .d = d, .dl = dl, .filter = filter),
      P(cb, p->s, p->sl, p->d, p->dl, p->n, p->v, p->filter))
ARRAY(vkCmdClearColorImage, VkImageSubresourceRange,
      P(VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearColorValue *c, uint32_t n,
        const VkImageSubresourceRange *v),
      P(cb, i, l, c, n, v), VkImage i; VkImageLayout l; VkClearColorValue c;, B(.i = i, .l = l, .c = *c),
      P(cb, p->i, p->l, &p->c, p->n, p->v))
ARRAY(vkCmdClearDepthStencilImage, VkImageSubresourceRange,
      P(VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearDepthStencilValue *c, uint32_t n,
        const VkImageSubresourceRange *v),
      P(cb, i, l, c, n, v), VkImage i; VkImageLayout l; VkClearDepthStencilValue c;, B(.i = i, .l = l, .c = *c),
      P(cb, p->i, p->l, &p->c, p->n, p->v))

// ---- the others

typedef struct { float c[4]; } P_vkCmdSetBlendConstants;
static VKAPI_ATTR void VKAPI_CALL put_vkCmdSetBlendConstants(VkCommandBuffer cb, const float c[4]) {
    if (!queued(cb, 16)) { real.vkCmdSetBlendConstants(cb, c); return; }
    memcpy(packet(OP_vkCmdSetBlendConstants, 16), c, 16);
    packed();
}
static void run_vkCmdSetBlendConstants(VkCommandBuffer cb, void *v) {
    real.vkCmdSetBlendConstants(cb, ((P_vkCmdSetBlendConstants *)v)->c);
}

typedef struct { VkBuffer buf; VkDeviceSize off, size; } P_vkCmdUpdateBuffer;
static VKAPI_ATTR void VKAPI_CALL put_vkCmdUpdateBuffer(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off,
                                                        VkDeviceSize size, const void *data) {
    size_t bytes = sizeof(P_vkCmdUpdateBuffer) + (size_t)size;
    if (!queued(cb, bytes)) { real.vkCmdUpdateBuffer(cb, buf, off, size, data); return; }
    P_vkCmdUpdateBuffer *p = packet(OP_vkCmdUpdateBuffer, bytes);
    *p = (P_vkCmdUpdateBuffer){buf, off, size};
    memcpy(p + 1, data, (size_t)size);
    packed();
}
static void run_vkCmdUpdateBuffer(VkCommandBuffer cb, void *v) {
    P_vkCmdUpdateBuffer *p = v;
    real.vkCmdUpdateBuffer(cb, p->buf, p->off, p->size, p + 1);
}

typedef struct {
    VkPipelineBindPoint point;
    VkPipelineLayout layout;
    uint32_t first, n, nd;
    const VkDescriptorSet *sets;
    const uint32_t *d;
} P_vkCmdBindDescriptorSets;
static VKAPI_ATTR void VKAPI_CALL put_vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint point,
        VkPipelineLayout layout, uint32_t first, uint32_t n, const VkDescriptorSet *sets, uint32_t nd, const uint32_t *d) {
    size_t bytes = sizeof(P_vkCmdBindDescriptorSets) + A8(sizeof *sets * n) + A8(sizeof *d * nd);
    if (!queued(cb, bytes)) { real.vkCmdBindDescriptorSets(cb, point, layout, first, n, sets, nd, d); return; }
    P_vkCmdBindDescriptorSets *p = packet(OP_vkCmdBindDescriptorSets, bytes);
    uint8_t *at = (uint8_t *)(p + 1);
    *p = (P_vkCmdBindDescriptorSets){point, layout, first, n, nd, NULL, NULL};
    p->sets = tail_copy(&at, sets, sizeof *sets * n), p->d = tail_copy(&at, d, sizeof *d * nd);
    packed();
}
static void run_vkCmdBindDescriptorSets(VkCommandBuffer cb, void *v) {
    P_vkCmdBindDescriptorSets *p = v;
    real.vkCmdBindDescriptorSets(cb, p->point, p->layout, p->first, p->n, p->sets, p->nd, p->d);
}

typedef struct { uint32_t first, n; const VkBuffer *buf; const VkDeviceSize *off, *size, *stride; } P_vkCmdBindVertexBuffers2;
static VKAPI_ATTR void VKAPI_CALL put_vkCmdBindVertexBuffers2(VkCommandBuffer cb, uint32_t first, uint32_t n,
        const VkBuffer *buf, const VkDeviceSize *off, const VkDeviceSize *size, const VkDeviceSize *stride) {
    size_t one = sizeof(VkDeviceSize) * n, bytes = sizeof(P_vkCmdBindVertexBuffers2) + sizeof *buf * n + 3 * one;
    if (!queued(cb, bytes)) { real.vkCmdBindVertexBuffers2(cb, first, n, buf, off, size, stride); return; }
    P_vkCmdBindVertexBuffers2 *p = packet(OP_vkCmdBindVertexBuffers2, bytes);
    uint8_t *at = (uint8_t *)(p + 1);
    p->first = first, p->n = n;
    p->buf = tail_copy(&at, buf, sizeof *buf * n), p->off = tail_copy(&at, off, one);
    p->size = tail_copy(&at, size, one), p->stride = tail_copy(&at, stride, one);
    packed();
}
static void run_vkCmdBindVertexBuffers2(VkCommandBuffer cb, void *v) {
    P_vkCmdBindVertexBuffers2 *p = v;
    real.vkCmdBindVertexBuffers2(cb, p->first, p->n, p->buf, p->off, p->size, p->stride);
}

typedef struct { uint32_t first, n; const VkBuffer *buf; const VkDeviceSize *off; } P_vkCmdBindVertexBuffers;
static VKAPI_ATTR void VKAPI_CALL put_vkCmdBindVertexBuffers(VkCommandBuffer cb, uint32_t first, uint32_t n,
                                                             const VkBuffer *buf, const VkDeviceSize *off) {
    size_t bytes = sizeof(P_vkCmdBindVertexBuffers) + (sizeof *buf + sizeof *off) * n;
    if (!queued(cb, bytes)) { real.vkCmdBindVertexBuffers(cb, first, n, buf, off); return; }
    P_vkCmdBindVertexBuffers *p = packet(OP_vkCmdBindVertexBuffers, bytes);
    uint8_t *at = (uint8_t *)(p + 1);
    p->first = first, p->n = n;
    p->buf = tail_copy(&at, buf, sizeof *buf * n), p->off = tail_copy(&at, off, sizeof *off * n);
    packed();
}
static void run_vkCmdBindVertexBuffers(VkCommandBuffer cb, void *v) {
    P_vkCmdBindVertexBuffers *p = v;
    real.vkCmdBindVertexBuffers(cb, p->first, p->n, p->buf, p->off);
}

typedef struct { uint32_t na, nr; const VkClearAttachment *a; const VkClearRect *r; } P_vkCmdClearAttachments;
static VKAPI_ATTR void VKAPI_CALL put_vkCmdClearAttachments(VkCommandBuffer cb, uint32_t na, const VkClearAttachment *a,
                                                            uint32_t nr, const VkClearRect *r) {
    size_t bytes = sizeof(P_vkCmdClearAttachments) + A8(sizeof *a * na) + A8(sizeof *r * nr);
    if (!queued(cb, bytes)) { real.vkCmdClearAttachments(cb, na, a, nr, r); return; }
    P_vkCmdClearAttachments *p = packet(OP_vkCmdClearAttachments, bytes);
    uint8_t *at = (uint8_t *)(p + 1);
    p->na = na, p->nr = nr;
    p->a = tail_copy(&at, a, sizeof *a * na), p->r = tail_copy(&at, r, sizeof *r * nr);
    packed();
}
static void run_vkCmdClearAttachments(VkCommandBuffer cb, void *v) {
    P_vkCmdClearAttachments *p = v;
    real.vkCmdClearAttachments(cb, p->na, p->a, p->nr, p->r);
}

// The structures below may carry a pNext chain, which no packet copies: such a call is made at once, after the queue.
static VKAPI_ATTR void VKAPI_CALL put_vkCmdPipelineBarrier2(VkCommandBuffer cb, const VkDependencyInfo *di) {
    size_t m = sizeof *di->pMemoryBarriers * di->memoryBarrierCount;
    size_t b = sizeof *di->pBufferMemoryBarriers * di->bufferMemoryBarrierCount;
    size_t i = sizeof *di->pImageMemoryBarriers * di->imageMemoryBarrierCount;
    size_t bytes = sizeof *di + A8(m) + A8(b) + A8(i);
    int here = queued(cb, bytes), chained = di->pNext != NULL;
    if (here) {
        for (uint32_t k = 0; k < di->memoryBarrierCount; k++) chained |= di->pMemoryBarriers[k].pNext != NULL;
        for (uint32_t k = 0; k < di->bufferMemoryBarrierCount; k++) chained |= di->pBufferMemoryBarriers[k].pNext != NULL;
        for (uint32_t k = 0; k < di->imageMemoryBarrierCount; k++) chained |= di->pImageMemoryBarriers[k].pNext != NULL;
        if (chained) drain();
    }
    if (!here || chained) { real.vkCmdPipelineBarrier2(cb, di); return; }
    VkDependencyInfo *p = packet(OP_vkCmdPipelineBarrier2, bytes);
    uint8_t *at = (uint8_t *)(p + 1);
    *p = *di;
    p->pMemoryBarriers = tail_copy(&at, di->pMemoryBarriers, m);
    p->pBufferMemoryBarriers = tail_copy(&at, di->pBufferMemoryBarriers, b);
    p->pImageMemoryBarriers = tail_copy(&at, di->pImageMemoryBarriers, i);
    packed();
}
static void run_vkCmdPipelineBarrier2(VkCommandBuffer cb, void *v) { real.vkCmdPipelineBarrier2(cb, v); }

static VKAPI_ATTR void VKAPI_CALL put_vkCmdBeginRendering(VkCommandBuffer cb, const VkRenderingInfo *ri) {
    const VkRenderingAttachmentInfo *z = ri->pDepthAttachment, *s = ri->pStencilAttachment;
    size_t one = sizeof(VkRenderingAttachmentInfo), c = one * ri->colorAttachmentCount;
    size_t bytes = sizeof *ri + A8(c) + 2 * A8(one);
    int here = queued(cb, bytes), chained = ri->pNext || (z && z->pNext) || (s && s->pNext);
    for (uint32_t i = 0; i < ri->colorAttachmentCount; i++) chained |= ri->pColorAttachments[i].pNext != NULL;
    if (here && chained) drain();
    if (!here || chained) { real.vkCmdBeginRendering(cb, ri); return; }
    VkRenderingInfo *p = packet(OP_vkCmdBeginRendering, bytes);
    uint8_t *at = (uint8_t *)(p + 1);
    *p = *ri;
    p->pColorAttachments = tail_copy(&at, ri->pColorAttachments, c);
    p->pDepthAttachment = tail_copy(&at, z, one), p->pStencilAttachment = tail_copy(&at, s, one);
    packed();
}
static void run_vkCmdBeginRendering(VkCommandBuffer cb, void *v) { real.vkCmdBeginRendering(cb, v); }

typedef struct {
    VkPipelineBindPoint point;
    VkPipelineLayout layout;
    uint32_t set, n;
    VkWriteDescriptorSet *w;
} P_vkCmdPushDescriptorSetKHR;

// The same call with 32 bytes a descriptor instead of 88: only what a descriptor of a push set can differ in. The
// recorder writes the VkWriteDescriptorSet structures again, in memory of its own that stays in its cache.
// doc: docs/dev/reference/vk-backend.md#small-descriptor-packets
enum { SMALL_MAX = 128, SMALL_SET = 1u << 31 };
typedef struct {
    uint32_t binding, type;
    union { VkDescriptorBufferInfo buffer; VkDescriptorImageInfo image; } info;
} SmallWrite;
_Static_assert(sizeof(SmallWrite) == 32, "a descriptor in four words");

static int is_buffer(uint32_t type) {
    return type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
}
static int is_image(uint32_t type) {
    return type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
}

static int fits_small(uint32_t n, const VkWriteDescriptorSet *w) {
    int bad = !n || n > SMALL_MAX;
    for (uint32_t i = 0; i < n && !bad; i++)
        bad = w[i].pNext || w[i].dstArrayElement || w[i].descriptorCount != 1 ||
              !(is_buffer(w[i].descriptorType) ? w[i].pBufferInfo != NULL
                                               : is_image(w[i].descriptorType) && w[i].pImageInfo);
    return !bad;
}

static void small_write(SmallWrite *to, const VkWriteDescriptorSet *w) {
    to->binding = w->dstBinding, to->type = (uint32_t)w->descriptorType;
    if (is_buffer(to->type)) to->info.buffer = *w->pBufferInfo;
    else to->info.image = *w->pImageInfo;
}

static VkWriteDescriptorSet full_write(const SmallWrite *s) {
    int buffer = is_buffer(s->type);
    return (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = s->binding,
        .descriptorCount = 1, .descriptorType = (VkDescriptorType)s->type,
        .pBufferInfo = buffer ? &s->info.buffer : NULL, .pImageInfo = buffer ? NULL : &s->info.image};
}

// Check mode: whether the recorder will make the call it was given.
static int same_write(const VkWriteDescriptorSet *a, const VkWriteDescriptorSet *b) {
    if (a->sType != b->sType || a->pNext != b->pNext || a->dstBinding != b->dstBinding ||
        a->dstArrayElement != b->dstArrayElement || a->descriptorCount != b->descriptorCount ||
        a->descriptorType != b->descriptorType) return 0;
    if (is_buffer(a->descriptorType)) {
        const VkDescriptorBufferInfo *x = a->pBufferInfo, *y = b->pBufferInfo;
        return y && x->buffer == y->buffer && x->offset == y->offset && x->range == y->range;
    }
    const VkDescriptorImageInfo *x = a->pImageInfo, *y = b->pImageInfo;
    return y && x->sampler == y->sampler && x->imageView == y->imageView && x->imageLayout == y->imageLayout;
}

static VKAPI_ATTR void VKAPI_CALL put_vkCmdPushDescriptorSetKHR(VkCommandBuffer cb, VkPipelineBindPoint point,
        VkPipelineLayout layout, uint32_t set, uint32_t n, const VkWriteDescriptorSet *w) {
    if (compact && cb == __atomic_load_n(&owned, __ATOMIC_RELAXED) && fits_small(n, w)) {
        P_vkCmdPushDescriptorSetKHR *p = packet(OP_vkCmdPushDescriptorSetKHR, sizeof *p + sizeof(SmallWrite) * n);
        *p = (P_vkCmdPushDescriptorSetKHR){point, layout, set, n | SMALL_SET, NULL};
        SmallWrite *s = (SmallWrite *)(p + 1);
        for (uint32_t i = 0; i < n; i++) small_write(&s[i], &w[i]);
        compact_sets++;
        for (uint32_t i = 0; compact == 2 && i < n; i++) {
            VkWriteDescriptorSet again = full_write(&s[i]);
            if (!same_write(&w[i], &again) && !compact_wrong++)
                rt_log("vk record: a small descriptor packet differs from its call (binding %u)", w[i].dstBinding);
        }
        packed();
        return;
    }
    size_t bytes = sizeof(P_vkCmdPushDescriptorSetKHR) + sizeof *w * n;
    int chained = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = w[i].descriptorCount;
        chained |= w[i].pNext != NULL;
        bytes += (w[i].pBufferInfo ? A8(sizeof *w->pBufferInfo * k) : 0) +
                 (w[i].pImageInfo ? A8(sizeof *w->pImageInfo * k) : 0) +
                 (w[i].pTexelBufferView ? A8(sizeof *w->pTexelBufferView * k) : 0);
    }
    int here = queued(cb, bytes);
    if (here && chained) drain();
    if (!here || chained) { real.vkCmdPushDescriptorSetKHR(cb, point, layout, set, n, w); return; }
    P_vkCmdPushDescriptorSetKHR *p = packet(OP_vkCmdPushDescriptorSetKHR, bytes);
    uint8_t *at = (uint8_t *)(p + 1);
    *p = (P_vkCmdPushDescriptorSetKHR){point, layout, set, n, NULL};
    p->w = tail_copy(&at, w, sizeof *w * n);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = w[i].descriptorCount;
        p->w[i].pBufferInfo = tail_copy(&at, w[i].pBufferInfo, sizeof *w->pBufferInfo * k);
        p->w[i].pImageInfo = tail_copy(&at, w[i].pImageInfo, sizeof *w->pImageInfo * k);
        p->w[i].pTexelBufferView = tail_copy(&at, w[i].pTexelBufferView, sizeof *w->pTexelBufferView * k);
    }
    packed();
}
static void run_vkCmdPushDescriptorSetKHR(VkCommandBuffer cb, void *v) {
    P_vkCmdPushDescriptorSetKHR *p = v;
    if (p->n & SMALL_SET) {
        static VkWriteDescriptorSet w[SMALL_MAX];   // the recorder thread's alone
        const SmallWrite *s = (const SmallWrite *)(p + 1);
        uint32_t n = p->n & ~SMALL_SET;
        for (uint32_t i = 0; i < n; i++) w[i] = full_write(&s[i]);
        real.vkCmdPushDescriptorSetKHR(cb, p->point, p->layout, p->set, n, w);
        return;
    }
    real.vkCmdPushDescriptorSetKHR(cb, p->point, p->layout, p->set, p->n, p->w);
}

// ---- the recorder

static void (*const run[OP_COUNT])(VkCommandBuffer, void *) = {
#define G(f)
#define I(f)
#define D(f)
#define EI(f)
#define ED(f)
#define C(f) [OP_##f] = run_##f,
#define EC(f) [OP_##f] = run_##f,
#include "vk_fns.inc"
#undef G
#undef I
#undef D
#undef EI
#undef ED
};

// The driver may write a command buffer through write-combined memory, whose stores an ordinary release store can
// overtake: the replay thread would then submit commands still in this processor's buffers. mkw-recomp measured GPU
// hangs from it with RADV on an RX 9070 XT.
static void done_to(uint64_t t) {
    __builtin_ia32_sfence();
    __atomic_store_n(&tail, t, __ATOMIC_RELEASE);
}

// Timed because a pause takes from about 10 to 140 cycles depending on the processor. Adapted from totk-pc-recomp
// runtime/vk_rec.c rec_main (MIT, Copyright (c) 2026 Valiantsin Dzerakh). doc: threads.md#the-recorders-poll
uint64_t vk_record_poll(const uint64_t *word, uint64_t seen, uint32_t us) {
    uint64_t v = __atomic_load_n(word, __ATOMIC_ACQUIRE), start = us && v == seen ? plat_now_ns() : 0;
    for (uint32_t i = 1; v == seen; i++) {
        __builtin_ia32_pause();
        v = __atomic_load_n(word, __ATOMIC_ACQUIRE);
        if (us ? !(i & 31) && plat_now_ns() - start >= us * 1000ull : i >= 1024) break;
    }
    return v;
}

static uint64_t next_head(uint64_t t) {   // the head once it is past t; t when the thread must end
    for (int end = 0; !end;) {
        uint64_t h = vk_record_poll(&head, t, own.poll_us);
        if (h != t) return h;
        own.sleeps++;
        plat_mutex_lock(&lock);
        __atomic_store_n(&sleeping, 1, __ATOMIC_SEQ_CST);
        while ((h = __atomic_load_n(&head, __ATOMIC_SEQ_CST)) == t && !stop && !live) plat_cond_wait(&wake, &lock);
        if (h == t && !stop) plat_cond_wait_ns(&wake, &lock, 2000000);
        __atomic_store_n(&sleeping, 0, __ATOMIC_SEQ_CST);
        end = stop;
        plat_mutex_unlock(&lock);
    }
    return t;
}

static void record_main(void *arg) {
    (void)arg;
    vk_sync_thread_mark("vk-record");
    uint64_t t = __atomic_load_n(&tail, __ATOMIC_RELAXED);
    for (uint64_t h; (h = next_head(t)) != t;) {
        for (uint32_t k = 1; t != h; k++) {
            uint64_t w = ring[t % RING];
            uint32_t op = (uint32_t)w;
            if (op) run[op](target, &ring[t % RING + 1]);
            t += w >> 32;
            if (!(k & 63)) done_to(t);
        }
        done_to(t);
    }
}

// ---- the parts

static void set_live(int on) {
    plat_mutex_lock(&lock);
    live = on;
    if (on) plat_cond_signal(&wake);
    plat_mutex_unlock(&lock);
}

void vk_record_begin(VkCommandBuffer cb) {
    if (!thread) return;
    target = cb;
    set_live(1);
    __atomic_store_n(&owned, cb, __ATOMIC_RELAXED);
}

void vk_record_end(void) {
    if (!thread || !owned) return;
    drain();
    __atomic_store_n(&owned, VK_NULL_HANDLE, __ATOMIC_RELAXED);
    set_live(0);
}

void vk_record_hold(VkCommandBuffer cb) {
    if (!thread || cb != __atomic_load_n(&owned, __ATOMIC_RELAXED)) return;
    drain();
    __atomic_store_n(&owned, VK_NULL_HANDLE, __ATOMIC_RELAXED);
}

void vk_record_release(VkCommandBuffer cb) {
    if (thread && live && cb == target) __atomic_store_n(&owned, cb, __ATOMIC_RELAXED);
}

uint64_t vk_record_calls(void) { return calls; }

uint64_t vk_record_small(uint64_t *wrong) {
    *wrong = compact_wrong;
    return compact_sets;
}

int vk_record_start(void) {
    head = tail = put = seen_tail = 0, calls = drains = drain_ns = full = wakes = 0;
    sleeping = live = stop = 0, owned = target = VK_NULL_HANDLE;
    compact_sets = compact_wrong = 0, compact = (int)cfg_int("vk-record-compact");
    if (!cfg_bool("vk-recorder")) return 1;
    own.poll_us = (uint32_t)cfg_int("vk-recorder-poll"), own.sleeps = 0;
    publish_every = (uint64_t)cfg_int("vk-recorder-batch");
    if (!publish_every) publish_every = plat_cpu_count() < FEW_CPUS ? PUBLISH_FEW : PUBLISH;
    thread = plat_thread_start(record_main, NULL, 1 << 20, "vk-record");
    if (!thread) return 0;
#define G(f)
#define I(f)
#define D(f)
#define EI(f)
#define ED(f)
#define C(f) real.f = f, f = put_##f;
#define EC(f) if ((real.f = f)) f = put_##f;
#include "vk_fns.inc"
#undef G
#undef I
#undef D
#undef EI
#undef ED
    return 1;
}

void vk_record_stop(void) {
    if (!thread) return;
    plat_mutex_lock(&lock);
    stop = 1;
    plat_cond_signal(&wake);
    plat_mutex_unlock(&lock);
    plat_thread_join(thread);
    thread = NULL;
#define G(f)
#define I(f)
#define D(f)
#define EI(f)
#define ED(f)
#define C(f) f = real.f;
#define EC(f) f = real.f;
#include "vk_fns.inc"
#undef G
#undef I
#undef D
#undef EI
#undef ED
    rt_log("vk record: %llu calls made by the recorder thread; the replay waited for it %llu times, %.1f ms in all, "
           "and for room %llu times", (unsigned long long)calls, (unsigned long long)drains, drain_ns / 1e6,
           (unsigned long long)full);
    rt_log("vk record: polls of %u us (0: 1024 pauses), %llu went to sleep; calls published every %llu words, %llu "
           "times to a sleeping recorder", own.poll_us, (unsigned long long)own.sleeps,
           (unsigned long long)publish_every, (unsigned long long)wakes);
    rt_log("vk record: %llu descriptor calls in small packets, %llu wrong%s", (unsigned long long)compact_sets,
           (unsigned long long)compact_wrong, compact == 2 ? "" : " (not compared)");
}
