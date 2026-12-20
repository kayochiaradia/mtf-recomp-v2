// Reuse the mirror decision for bytes already requested by a read in the same recording.
// The replay thread alone owns these entries. Other threads can invalidate them via the epoch.
// doc: docs/dev/reference/vk-memory.md#mirror-refresh
#pragma once
#include "vk_int.h"

typedef struct {
    uint64_t epoch;
    uintptr_t base;
    uint64_t size, first, end;
    VkBuffer mirror;
} VkReadSpan;

enum { VK_READ_SLOTS = 256 };
typedef struct {
    uint64_t epoch, requests, hits;
    VkReadSpan entries[VK_READ_SLOTS];
} VkReadCache;

// Pool changes hold the lock. A new recording can also invalidate its own entries. A concurrent hit
// before invalidation is an earlier read of this job. Its resources stay live through the fence
// and its granules are already marked.
static inline void vk_reads_changed(VkReadCache *cache) {
    __atomic_add_fetch(&cache->epoch, 1, __ATOMIC_RELEASE);
}

static inline VkReadSpan *vk_read_slot(VkReadCache *cache, const uint8_t *host) {
    uintptr_t key = (uintptr_t)host;
    return &cache->entries[((key >> 16) ^ (key >> 24)) % VK_READ_SLOTS];
}

// doc: docs/dev/reference/vk-memory.md#mirror-refresh
static inline int vk_reads_hit(VkReadCache *cache, uint8_t *host, uint64_t run, uint64_t size, VkSpan *out) {
    VkReadSpan *s = vk_read_slot(cache, host);
    cache->requests++;
    uint64_t off = (uintptr_t)host - s->base;
    if (off >= s->size || off < s->first || off >= s->end || s->epoch != __atomic_load_n(&cache->epoch, __ATOMIC_ACQUIRE)) return 0;
    uint64_t avail = s->size - off;
    if (avail > run) avail = run;
    uint64_t need = size && size < avail ? size : avail;
    if (need > s->end - off) return 0;
    *out = (VkSpan){s->mirror, off, host, avail};
    cache->hits++;
    return 1;
}
