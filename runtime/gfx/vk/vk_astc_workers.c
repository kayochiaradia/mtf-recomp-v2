// CPU fallback for large ASTC uploads. The replay thread owns submission and shutdown. Each worker decodes
// independent complete rows of blocks and sleeps between uploads. doc: docs/dev/reference/vk-formats.md#cpu-decoding-of-astc
#include "vk_astc.h"

#include "base/cfg.h"
#include "base/log.h"
#include "platform/platform.h"

enum { MAX_HELPERS = 7, BLOCKS_PER_LANE = 2048 };

typedef struct {
    const uint8_t *blocks;
    uint8_t *rgba;
    uint32_t width, height, bw, bh;
    bool srgb;
} Slice;

typedef struct {
    PlatThread *thread;
    Slice slice;
    bool ready;
} Worker;

static Worker g_workers[MAX_HELPERS];
static PlatMutex g_lock;
static PlatCond g_work, g_done;
static unsigned g_started, g_pending;
static bool g_initialized, g_stop;

static void decode(const Slice *s) {
    astc_decode_ldr(s->blocks, s->width, s->height, s->bw, s->bh, s->srgb, s->rgba);
}

static void worker_main(void *arg) {
    Worker *w = arg;
    plat_mutex_lock(&g_lock);
    for (;;) {
        while (!w->ready && !g_stop) plat_cond_wait(&g_work, &g_lock);
        if (g_stop) break;
        Slice s = w->slice;
        w->ready = false;
        plat_mutex_unlock(&g_lock);
        decode(&s);
        plat_mutex_lock(&g_lock);
        if (!--g_pending) plat_cond_signal(&g_done);
    }
    plat_mutex_unlock(&g_lock);
}

static void start_workers(void) {
    uint32_t lanes = (uint32_t)cfg_int("vk-astc-threads");
    if (!lanes) lanes = plat_cpu_count() / 2;
    for (unsigned i = 0; i < MAX_HELPERS && i + 1 < lanes; i++) {
        Worker *w = &g_workers[i];
        w->thread = plat_thread_start(worker_main, w, 0, "vk-astc");
        if (!w->thread) {
            rt_log("vk tex: could start %u ASTC helpers; continuing with those and the replay thread", g_started);
            break;
        }
        g_started++;
    }
    g_initialized = true;
}

void vk_astc_decode_upload(const uint8_t *blocks, uint32_t width, uint32_t height, uint32_t bw, uint32_t bh,
                           bool srgb, uint8_t *rgba) {
    if (!width || !height || bw < 4 || bh < 4 || bw > 12 || bh > 12) return;
    uint32_t cols = (width - 1) / bw + 1, rows = (height - 1) / bh + 1;
    uint64_t lanes = (uint64_t)cols * rows / BLOCKS_PER_LANE;
    if (lanes > rows) lanes = rows;
    if (lanes > 1 && !g_initialized) start_workers();
    if (lanes > g_started + 1) lanes = g_started + 1;
    if (lanes < 2) {
        astc_decode_ldr(blocks, width, height, bw, bh, srgb, rgba);
        return;
    }
    plat_mutex_lock(&g_lock);
    Slice s;
    for (unsigned i = 0; i < lanes; i++) {
        uint64_t first = (uint64_t)rows * i / lanes, end = (uint64_t)rows * (i + 1) / lanes;
        uint64_t y = first * bh, bottom = end * bh;
        s = (Slice){blocks + first * cols * 16, rgba + y * width * 4, width,
                    (uint32_t)((bottom < height ? bottom : height) - y), bw, bh, srgb};
        if (i + 1 < lanes) {
            g_workers[i].slice = s;
            g_workers[i].ready = true;
        }
    }
    g_pending = (unsigned)lanes - 1;
    plat_cond_broadcast(&g_work);
    plat_mutex_unlock(&g_lock);
    decode(&s);
    plat_mutex_lock(&g_lock);
    while (g_pending) plat_cond_wait(&g_done, &g_lock);
    plat_mutex_unlock(&g_lock);
}

void vk_astc_workers_stop(void) {
    if (!g_initialized) return;
    plat_mutex_lock(&g_lock);
    g_stop = true;
    plat_cond_broadcast(&g_work);
    plat_mutex_unlock(&g_lock);
    for (unsigned i = 0; i < g_started; i++) plat_thread_join(g_workers[i].thread);
    g_started = 0;
    g_stop = g_initialized = false;
}
