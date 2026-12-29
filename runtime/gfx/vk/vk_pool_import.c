// The helper thread of --vk-pools-lazy 1 to 3 (with 1, only the pool of the GPU's buffers): queued pools are imported one
// at a time in the order the game made them, below normal priority, so the game's loader threads do not wait for the
// driver's host-memory import (it
// walks and pins the pages under a lock of the driver's, and the replay thread queued on it: plano-25). The queue
// holds tickets, not pointers: vk_pool.c's table moves its entries, and a pool may be finalized or imported at its
// first use before the helper reaches it (vk_pool_bg_import says what is left to do). doc: docs/dev/reference/vk-memory.md#lazy-import
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"
#include "vk_pool_import.h"

typedef struct { const uint8_t *lo; uint64_t id; } Ticket;

static PlatMutex g_tlock;      // the queue, the thread and the flags below; taken alone (never with vk_pool.c's)
static PlatCond g_tcond;       // a ticket came, the run ends, or the helper went idle
static Ticket *g_q;
static size_t g_head, g_tail, g_cap;   // the tickets not taken are [g_head, g_tail)
static PlatThread *g_thr;
static int g_stop;             // the run ends: take no more
static int g_busy;             // the helper is in vk_pool_bg_import
static int g_no_thread;        // the thread could not be started: the pools wait for their first use

static void helper(void *arg) {
    (void)arg;
    plat_thread_background();
    // A fatal error in an import ends the run on this thread: the end must not wait for (join) the thread it runs on.
    vk_sync_thread_mark("vk-pool-import");
    plat_mutex_lock(&g_tlock);
    for (;;) {
        while (!g_stop && g_head == g_tail) plat_cond_wait(&g_tcond, &g_tlock);
        if (g_stop) break;
        Ticket t = g_q[g_head++];
        if (g_head == g_tail) g_head = g_tail = 0;
        g_busy = 1;
        plat_mutex_unlock(&g_tlock);
        vk_pool_bg_import(t.lo, t.id);
        plat_mutex_lock(&g_tlock);
        g_busy = 0;
        plat_cond_broadcast(&g_tcond);
    }
    g_busy = 0;
    plat_cond_broadcast(&g_tcond);
    plat_mutex_unlock(&g_tlock);
}

void vk_pool_bg_add(const uint8_t *lo, uint64_t id) {
    plat_mutex_lock(&g_tlock);
    if (!g_thr && !g_no_thread && !g_stop) {
        g_thr = plat_thread_start(helper, NULL, 256 << 10, "vk-pool-import");
        if (!g_thr) {
            g_no_thread = 1;
            rt_log("vk pool: no thread could be started for the background import: pools the CPU can access are "
                   "imported when a command first addresses them (vk-memory.md#lazy-import)");
        }
    }
    if (g_thr && !g_stop) {
        if (g_tail == g_cap && g_head) {   // the taken tickets' room used again
            memmove(g_q, g_q + g_head, (g_tail - g_head) * sizeof *g_q);
            g_tail -= g_head, g_head = 0;
        }
        if (g_tail == g_cap) {
            g_cap = g_cap ? g_cap * 2 : 1024;
            g_q = realloc(g_q, g_cap * sizeof *g_q);
            if (!g_q) rt_fatal("vk: out of host memory for the pools' import queue");
        }
        g_q[g_tail++] = (Ticket){lo, id};
        plat_cond_signal(&g_tcond);
    }
    plat_mutex_unlock(&g_tlock);
}

void vk_pool_bg_stop(void) {
    plat_mutex_lock(&g_tlock);
    g_stop = 1;
    plat_cond_broadcast(&g_tcond);
    PlatThread *t = g_thr;
    plat_mutex_unlock(&g_tlock);
    if (t) plat_thread_join(t);   // after the import it is in: vk_pool.c's table is still whole
    plat_mutex_lock(&g_tlock);
    free(g_q);
    g_q = NULL, g_head = g_tail = g_cap = 0;
    g_thr = NULL, g_stop = 0, g_busy = 0, g_no_thread = 0;
    plat_mutex_unlock(&g_tlock);
}

int vk_pool_bg_idle(uint64_t timeout_ns) {
    uint64_t end = plat_now_ns() + timeout_ns;
    plat_mutex_lock(&g_tlock);
    while ((g_head != g_tail || g_busy) && g_thr) {
        uint64_t now = plat_now_ns();
        if (now >= end || !plat_cond_wait_ns(&g_tcond, &g_tlock, end - now)) break;
    }
    int idle = !g_busy && (g_head == g_tail || !g_thr);
    plat_mutex_unlock(&g_tlock);
    return idle;
}

int vk_pool_bg_pending(void) {
    plat_mutex_lock(&g_tlock);
    int pending = g_thr && (g_busy || g_head != g_tail);
    plat_mutex_unlock(&g_tlock);
    return pending;
}
