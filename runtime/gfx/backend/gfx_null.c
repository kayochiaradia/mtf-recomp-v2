// The null graphics back end: no GPU. doc: docs/dev/reference/gfx-backend.md#the-null-back-end
//
// Every submission completes at once and advances the fence. Of what a GPU would do, only the effects the CPU can
// see in memory are carried out, in stream order: event signals, counter reports, value reports, buffer copies, buffer
// fills and uniform-buffer updates (the GPU's writes land in the game's memory, CPU-visible pool or not, as on the
// console). Draws, dispatches, clears and texture copies produce nothing. What this changes for the game is listed in
// docs/dev/reference/gfx-backend.md#what-the-null-back-end-changes.
// Idea and effect list from mkw-recomp 6de36c19 runtime/gfx/nvn/host/gfx_null.c (MIT); written for this format.
#include "gfx_backends.h"

#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "nvn/nvn.h"
#include "nvn/nvn_ids.h"

static uint64_t g_fence, g_presents, g_records;

static uint8_t *mem(uint64_t gpu, uint64_t size, const char *what) {
    uint64_t avail;
    uint8_t *p = gfx_gpu_to_host(gpu, &avail);
    if (!p || size > avail)
        rt_fatal("gfx null: %s at GPU %#llx (%llu bytes) is not inside a memory pool", what, (unsigned long long)gpu,
                 (unsigned long long)size);
    return p;
}

static void signal_event(const uint64_t *w) {   // e(gpu, cpu) i(mode) i(location) i(flags) u(value)
    uint32_t *v = (uint32_t *)(void *)mem(w[0], 4, "event");
    if ((int32_t)w[2] == NVN_EVENT_SIGNAL_MODE_ADD) __atomic_fetch_add(v, (uint32_t)w[5], __ATOMIC_RELEASE);
    else __atomic_store_n(v, (uint32_t)w[5], __ATOMIC_RELEASE);
}

// NVNcounterData {counter, timestamp}: the timestamp in the front end's GPU clock (nanoseconds); every counter the
// null GPU cannot measure (samples passed, primitives...) reports 0.
static void report_counter(const uint64_t *w) {   // i(type) I(address)
    uint64_t d[2] = {0, gfx_now_ns()};
    memcpy(mem(w[1], 16, "counter report"), d, 16);
}

static void effects(const NvnOp *op) {
    const uint64_t *w = NVN_OP_WORDS(op);
    switch (op->proc) {
    case NVN_ID_nvnCommandBufferSignalEvent: signal_event(w); break;
    case NVN_ID_nvnCommandBufferReportCounter: report_counter(w); break;
    case NVN_ID_nvnCommandBufferReportValue: {   // u(value) I(address): 4 bytes
        uint32_t v = (uint32_t)w[0];
        memcpy(mem(w[1], 4, "value report"), &v, 4);
        break;
    }
    case NVN_ID_nvnCommandBufferCopyBufferToBuffer:   // I(src) I(dst) I(size) i(flags)
        if (w[2]) memmove(mem(w[1], w[2], "copy target"), mem(w[0], w[2], "copy source"), w[2]);
        break;
    case NVN_ID_nvnCommandBufferClearBuffer: {   // I(address) I(size) u(value)
        uint8_t *d = mem(w[0], w[1], "buffer fill");
        uint32_t v = (uint32_t)w[2];
        for (uint64_t i = 0; i + 4 <= w[1]; i += 4) memcpy(d + i, &v, 4);
        break;
    }
    case NVN_ID_nvnCommandBufferUpdateUniformBuffer: {   // I(buffer) I(size) I(offset) I(n) a1(data)
        if (w[2] > w[1] || w[3] > w[1] - w[2]) rt_fatal("gfx null: uniform update past its buffer");
        if (w[3]) memcpy(mem(w[0] + w[2], w[3], "uniform update"), &w[4], w[3]);
        break;
    }
    default: break;
    }
}

static void submit(const GfxSubmit *s) {
    for (const uint8_t *p = s->s.ops, *end = s->s.ops + s->s.bytes; p < end; p += ((const NvnOp *)p)->words * 8u)
        effects((const NvnOp *)p);
    g_records += s->s.count;
    __atomic_add_fetch(&g_fence, 1, __ATOMIC_ACQ_REL);
}

static uint64_t fence(void) { return __atomic_load_n(&g_fence, __ATOMIC_ACQUIRE); }
static int wait(uint64_t value, uint64_t timeout_ns) { (void)timeout_ns; return value <= fence(); }
static void present(const GfxPresent *p) { (void)p; g_presents++; }

// No texel data: reads give zeros (gfx-backend.md lists it).
static void read_texels(const GfxTexels *t) {
    const NvnTexView *v = gfx_texview(t->texview);
    uint64_t w = (uint64_t)(t->region[3] > 0 ? t->region[3] : 1), h = (uint64_t)(t->region[4] > 0 ? t->region[4] : 1);
    uint64_t d = (uint64_t)(t->region[5] > 0 ? t->region[5] : 1), bpb = v && v->L.bpb ? v->L.bpb : 4;
    uint64_t row = t->row_stride ? t->row_stride : w * bpb, img = t->image_stride ? t->image_stride : row * h;
    for (uint64_t z = 0; z < d; z++) memset(t->host + z * img, 0, row * h);
}
static void write_texels(const GfxTexels *t) { (void)t; }
static void host_write(const GfxHostWrite *w) { (void)w; }   // no GPU copies to refresh

static void device(const GfxDevice *d) { (void)d; }   // nothing is drawn: the modes change no CPU-visible effect
static void pool(const GfxPool *p, int alive) { (void)p, (void)alive; }
static void map(const GfxMap *m) { (void)m; }   // the front end's page table is what mem() reads through
static void texview(uint32_t id, const NvnTexView *v) { (void)id, (void)v; }
static void sampler(uint32_t id, const uint8_t *s) { (void)id, (void)s; }
static void shader(const GfxShader *s) { (void)s; }
static void program(const GfxProgram *p, int alive) { (void)p, (void)alive; }

static void finish(void) {
    rt_log("gfx null: %llu submissions (%llu records), %llu presents", (unsigned long long)g_fence,
           (unsigned long long)g_records, (unsigned long long)g_presents);
}

const GfxBackend gfx_null_backend = {
    .name = "null",
    .device = device,
    .pool = pool,
    .map = map,
    .texview = texview,
    .sampler = sampler,
    .shader = shader,
    .program = program,
    .submit = submit,
    .fence = fence,
    .completed = fence,
    .wait = wait,
    .released = fence,
    .wait_released = wait,
    .present = present,
    .read_texels = read_texels,
    .write_texels = write_texels,
    .host_write = host_write,
    .finish = finish,
};
