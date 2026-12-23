// Held jobs: who holds them.
// doc: docs/dev/reference/vk-backend.md#held-jobs
#include <stdlib.h>
#include <string.h>

#include "nvn/nvn_cmd.h"
#include "nvn/nvn_ids.h"
#include "vk_hold.h"

uint32_t g_hold_cmd = NVN_ID_COUNT;

// ---- who holds (replay thread)
enum { ROWS = 1024, PROBES = 32, SHOWN = 24 };
typedef struct { VkHoldAt at; VkHoldWhy why; uint32_t cmd; uint64_t times, jobs, last; } Row;
static Row g_row[ROWS];
static uint64_t g_lost, g_job;   // notes with no row left; jobs recorded so far

void vk_hold_note(VkHoldWhy why, const VkHoldAt *at) {
    uint32_t cmd = why == WHY_FILL ? NVN_ID_COUNT : g_hold_cmd;
    uint64_t key = ((uintptr_t)at->pool >> 12) * 31 + (at->off >> 4) * 7 + at->n + why * 131u + cmd;
    for (unsigned i = 0; i < PROBES; i++) {
        Row *r = &g_row[(key + i) % ROWS];
        if (!r->times) r->at = *at, r->why = why, r->cmd = cmd, r->last = ~0ull;
        else if (r->why != why || r->cmd != cmd || r->at.pool != at->pool || r->at.off != at->off || r->at.n != at->n) continue;
        r->times++;
        if (r->last != g_job) r->last = g_job, r->jobs++;
        return;
    }
    g_lost++;
}

void vk_hold_job(void) { g_job++; }

// ---- the run
void vk_hold_start(void) {
    memset(g_row, 0, sizeof g_row);
    g_lost = g_job = 0, g_hold_cmd = NVN_ID_COUNT;
}

static int more_jobs(const void *a, const void *b) {
    const Row *x = a, *y = b;
    return (x->jobs < y->jobs) - (x->jobs > y->jobs);
}

void vk_hold_log(void) {
    static const char *const WHY[WHY_N] = {
        "", "a read of bytes the GPU writes", "a read beside such bytes, too large to copy", "a read of a pool without a mirror",
        "a copy's source", "a write past one page", "a small write, its page not steady yet",
        "a small write, the page's first for a while", "a small write, no room left", "a pool's first fill"};
    qsort(g_row, ROWS, sizeof *g_row, more_jobs);
    uint64_t rows = 0;
    while (rows < ROWS && g_row[rows].times) rows++;
    if (rows)
        rt_log("vk hold: %llu uses of the game's memory in place that hold jobs (%llu more did not fit); most jobs first:",
               (unsigned long long)rows, (unsigned long long)g_lost);
    for (uint64_t i = 0; i < rows && i < SHOWN; i++) {
        const Row *r = &g_row[i];
        const char *cmd = nvn_cmd_name((int)r->cmd);
        rt_log("vk hold:   %llu jobs, %llu times: %s, %s: %llu bytes at %#llx of the pool at %p (%.1f MiB, flags %#x)",
               (unsigned long long)r->jobs, (unsigned long long)r->times, WHY[r->why], cmd ? cmd : "a part's end",
               (unsigned long long)r->at.n, (unsigned long long)r->at.off, (const void *)r->at.pool,
               (double)r->at.pool_size / 1048576.0, r->at.flags);
    }
}
