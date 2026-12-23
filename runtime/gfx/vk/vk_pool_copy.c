// Copy mode, for a driver without host import (or --vk-pools copy): each pool is a device buffer of its own; at each
// job's start the pages the CPU wrote are uploaded through the job's staging arena, and at its end the ranges the GPU
// wrote are copied to staging and written into the game's memory by the completion thread before the job's other
// posts. A page whose GPU write-back is still pending waits (its CPU bytes would overwrite the GPU's). Copies need the
// host's write tracking. doc: docs/dev/reference/vk-memory.md#copy-mode
#include <stdlib.h>
#include <string.h>

#include "vk_pool_int.h"

typedef struct { uint8_t *host; uint64_t n; } WbRange;
static WbRange *g_wbr;         // the ranges the job being recorded writes (replay thread)
static uint32_t g_nwbr, g_wbr_cap;
static uint64_t g_up_bytes, g_up_jobs, g_up_regions, g_up_ns, g_wb_bytes, g_deferred;
static uint64_t *g_pages;      // plat_mem_written's output (replay thread, under g_pool_lock)
static uint64_t g_pages_cap;

void vk_pool_copy_start(void) { g_up_bytes = g_up_jobs = g_up_regions = g_up_ns = g_wb_bytes = g_deferred = 0; }

// The pool's own device buffer (device-local memory, host memory if that is full).
int vk_pool_copy_make(uint8_t *lo, uint64_t size, VkBuf *b) {
    if (vk_buf_make(b, size, VK_POOL_USAGE, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "pool copy")) return 1;
    return vk_buf_make(b, size, VK_POOL_USAGE, 0, "pool copy") ||
           (rt_log("vk pool: no memory for a copy of %llu bytes at %p", (unsigned long long)size, (void *)lo), 0);
}

void vk_pool_copy_wrote(uint8_t *host, uint64_t n) {
    if (g_nwbr == g_wbr_cap) {
        g_wbr_cap = g_wbr_cap ? g_wbr_cap * 2 : 256;
        g_wbr = realloc(g_wbr, g_wbr_cap * sizeof *g_wbr);
        if (!g_wbr) rt_fatal("vk: out of host memory for the pool copies' write-backs");
    }
    g_wbr[g_nwbr++] = (WbRange){host, n};
}

static void pages_cap(uint64_t n) {   // g_pool_lock held
    if (n / 4096 + 1 <= g_pages_cap) return;
    g_pages_cap = n / 4096 + 1;
    g_pages = realloc(g_pages, g_pages_cap * sizeof *g_pages);
    if (!g_pages) rt_fatal("vk: out of host memory for the pools' page lists");
}

static void upload(VkCommandBuffer cb, VkArena *arena, Import *m, uint64_t pg, uint64_t count, int *barrier) {
    uint64_t off = pg << 12, len = count << 12, n = (uint64_t)(m->hi - m->lo);
    if (off + len > n) len = n - off;
    VkBuffer sb;
    VkDeviceSize so;
    uint8_t *st = vk_arena_get(arena, len, 16, &sb, &so);
    memcpy(st, m->lo + off, len);
    if (!*barrier) vk_pool_barrier(cb, 0), *barrier = 1;
    VkBufferCopy c = {so, off, len};
    vkCmdCopyBuffer(cb, sb, m->buf, 1, &c);
    g_up_bytes += len, g_up_regions++;
}

// The pages of one pool the CPU wrote, through staging into its buffer, in runs of up to 16 MiB. A page whose
// write-back is pending (a job not completed writes it) waits: its host bytes do not have the GPU's yet.
static void copy_pool(VkCommandBuffer cb, VkArena *arena, Import *m, uint64_t completed, int *barrier) {
    uint64_t lo = (uint64_t)(uintptr_t)m->lo, n = (uint64_t)(m->hi - m->lo), npages = n >> 12, nw = (npages + 63) / 64;
    pages_cap(n);
    int64_t got = plat_mem_written(lo, n, g_pages, 1);
    if (got < 0 || m->fresh) {
        for (uint64_t pg = 0; pg < npages; pg++) m->dirty[pg >> 6] |= 1ull << (pg & 63);
        m->fresh = 0;
    }
    for (int64_t p = 0; p < got; p++) {
        uint64_t pg = (g_pages[p] - lo) >> 12;
        if (pg < npages) m->dirty[pg >> 6] |= 1ull << (pg & 63);
    }
    uint64_t start = 0, count = 0;
    for (uint64_t w = 0; w < nw; w++) {
        if (!m->dirty[w] && !count) continue;
        for (uint64_t b = 0; b < 64; b++) {
            uint64_t pg = w * 64 + b;
            int set = pg < npages && (m->dirty[w] >> b & 1), take = set && m->wb[pg] <= completed;
            g_deferred += set && !take;
            if (take) {
                m->dirty[w] &= ~(1ull << b);
                if (!count) start = pg;
                if (++count < 4096) continue;
            }
            if (count) upload(cb, arena, m, start, count, barrier), count = 0;
        }
    }
    if (count) upload(cb, arena, m, start, count, barrier);
}

void vk_pool_copy_up(VkCommandBuffer cb, VkArena *arena) {
    uint64_t t0 = plat_now_ns(), completed = vk_sync_completed();
    int barrier = 0;
    plat_mutex_lock(&g_pool_lock);
    for (uint32_t i = 0; i < g_pool_nimp; i++)
        if (!g_pool_imp[i].dead_after && g_pool_imp[i].copy) copy_pool(cb, arena, &g_pool_imp[i], completed, &barrier);
    plat_mutex_unlock(&g_pool_lock);
    if (barrier) vk_pool_barrier(cb, 1);
    g_up_jobs++, g_up_ns += plat_now_ns() - t0;
}

static int cmp_wb(const void *a, const void *b) {
    const WbRange *x = a, *y = b;
    return (x->host > y->host) - (x->host < y->host);
}

// The ranges the job wrote, copied to staging at its end; the completion thread writes them into the game's memory
// before the job's other posts (vk_sync.c finish_posts), so a report or event never comes before the data.
void vk_pool_job_end(VkCommandBuffer cb, VkJob *j) {
    if (g_pool_mode != POOLS_COPY || !g_nwbr) return;
    qsort(g_wbr, g_nwbr, sizeof *g_wbr, cmp_wb);
    uint32_t k = 0;
    for (uint32_t i = 1; i < g_nwbr; i++) {   // merge overlapping and touching ranges
        if (g_wbr[i].host <= g_wbr[k].host + g_wbr[k].n) {
            uint8_t *end = g_wbr[i].host + g_wbr[i].n;
            if (end > g_wbr[k].host + g_wbr[k].n) g_wbr[k].n = (uint64_t)(end - g_wbr[k].host);
        } else {
            g_wbr[++k] = g_wbr[i];
        }
    }
    VkMemoryBarrier2 before = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 1, &before};
    vkCmdPipelineBarrier2(cb, &di);
    plat_mutex_lock(&g_pool_lock);
    for (uint32_t i = 0; i <= k; i++) {
        uint8_t *h = g_wbr[i].host;
        uint64_t left = g_wbr[i].n;
        Import *m;
        while (left && (m = vk_pool_find(h)) && m->copy) {   // a range may run on into the next pool
            uint64_t off = (uint64_t)(h - m->lo), len = (uint64_t)(m->hi - h) < left ? (uint64_t)(m->hi - h) : left;
            if (len > (1u << 30)) len = 1u << 30;
            VkBuffer sb;
            VkDeviceSize so;
            uint8_t *st = vk_arena_get(j->arena, len, 16, &sb, &so);
            VkBufferCopy c = {off, so, len};
            vkCmdCopyBuffer(cb, m->buf, sb, 1, &c);
            vk_job_post(j, VKP_COPYBACK, (uint64_t)(uintptr_t)h, (uint32_t)len, (uint64_t)(uintptr_t)st);
            for (uint64_t pg = off >> 12; pg <= (off + len - 1) >> 12; pg++) m->wb[pg] = j->seq;
            g_wb_bytes += len, h += len, left -= len;
        }
    }
    plat_mutex_unlock(&g_pool_lock);
    VkMemoryBarrier2 after = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_COPY_BIT,
                              VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
    di.pMemoryBarriers = &after;
    vkCmdPipelineBarrier2(cb, &di);
    g_nwbr = 0;
}

void vk_pool_copy_counts(uint64_t *up, uint64_t *back) { *up = g_up_bytes, *back = g_wb_bytes; }

void vk_pool_copy_end(uint32_t copies) {
    if (g_pool_mode == POOLS_COPY)
        rt_log("vk pool: copies at the end: %u pools; %llu jobs uploaded %.1f MiB in %llu ranges (%.3f ms a job), %.1f "
               "MiB written back, %llu page uploads waited for a write-back", copies, (unsigned long long)g_up_jobs,
               g_up_bytes / 1048576.0, (unsigned long long)g_up_regions,
               g_up_jobs ? g_up_ns / 1e6 / (double)g_up_jobs : 0.0, g_wb_bytes / 1048576.0,
               (unsigned long long)g_deferred);
    free(g_wbr), free(g_pages);
    g_wbr = NULL, g_pages = NULL, g_nwbr = g_wbr_cap = 0, g_pages_cap = 0;
}
