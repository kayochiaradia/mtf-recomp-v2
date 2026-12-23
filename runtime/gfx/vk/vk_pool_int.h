// vk_pool.c's table of the game's pools, shared with the files that took parts of its work: vk_pool_lazy.c (imports
// not made when the pool was) and vk_pool_copy.c (copy mode, for a driver without host import). Only these include it.
// g_pool_lock is held for every access to the table unless said. doc: docs/dev/reference/vk-memory.md#pools
#pragma once
#include "vk_hold.h"
#include "vk_int.h"

typedef struct VkWrote { uint64_t from, to; } VkWrote;

typedef struct {
    uint8_t *lo, *hi;          // the imported host range (aligned outwards to the import alignment)
    uint64_t serial;
    uint32_t flags;            // NVNmemoryPoolFlags
    VkBuffer buf;
    VkDeviceMemory mem;
    uint64_t dead_after;       // finalized: freed once the GPU completed this fence value (0: live)
    int mstate;                // M_WANTED: requested on read. M_DIRECT: keep reading the import.
    unsigned mirror_jobs;          // --vk-mirror-sync job: submissions left to refresh after a read
    int mirror_ready;              // --vk-mirror-sync job: this submission ran the write-watch check before drawing
    uint64_t read_job;             // --vk-mirror-sync use: the last job that reads the mirror (refreshed for it)
    VkBuf mirror;              // M_ON: the device-local copy of [lo, hi); copy mode: the pool's own buffer
    uint8_t *gw;               // a bit per 64 KiB granule the GPU writes: read from the import (NULL: none)
    struct VkWrote *wrote;     // the exact byte ranges the GPU writes, sorted and apart (gw says 64 KiB, too much for a
    uint32_t nwrote, wrote_cap;   // small read beside them); wrote_lost: more than kept, gw decides alone
    int wrote_lost;
    int copy;                  // copy mode: buf is mirror.buf, no import
    int fresh;                 // copy mode: uploaded whole at the next job
    uint64_t *dirty;           // copy mode: a bit per 4 KiB page the CPU wrote and the GPU has not been given
    uint64_t *wb;              // copy mode: per 4 KiB page, the last job that writes it back (pending until done)
    int imp;                   // IMP_DONE, or not imported yet (buf and mem null): IMP_LAZY, IMP_QUEUED, IMP_BUSY
    int prefault;              // the helper may read one byte per page before calling the driver
    uint64_t id;               // the creation number: with lo, finds the entry again after the lock was let go
    uint64_t *rg;              // sync use or lazy: a bit per 64 KiB granule the job being recorded reads through
                               // the mirror (asked for its written pages after the recording, then cleared)
    uint64_t *asked;           // granules already brought up to date for job asked_job (after rg, same allocation)
    uint64_t asked_job;
    uint64_t *filled;          // lazy: granules copied at least once, stored after asked in the same allocation
    int fill;                  // --vk-mirror-early: made while a job that reads it was recorded; copied whole before
                               // the first job that reads it through the mirror runs (refresh_read)
    int ahead;                 // --vk-mirror-ahead: made at a present, not read through the mirror yet (counts in
                               // g_unused_bytes until its first read, its finalize or the end)
    uint64_t ahead_off;        // --vk-mirror-ahead: [0, ahead_off) of the mirror is copied, the rest not yet (0: whole)
    uint64_t ahead_wait;       // --vk-mirror-ahead: not looked at again before this present
} Import;

enum { M_NONE, M_WANTED, M_ON, M_REFUSED, M_DIRECT };
// IMP_DONE: imported (or tried: buf null when the driver refused), or a copy. IMP_LAZY: at first buffer use only.
// IMP_QUEUED: the helper's, or its first use's if that comes first. IMP_BUSY: being imported
// with g_pool_lock let go (vk-pools-lazy 2); never finalized meanwhile (vk_pool_gone waits), so never freed by gc.
// IMP_STAGED: CPU-visible. A read can fill the mirror from staging. A write still needs the real host mapping.
enum { IMP_DONE, IMP_LAZY, IMP_QUEUED, IMP_BUSY, IMP_STAGED };
enum { GRAN_SHIFT = 16 };
enum { POOLS_UNDECIDED = -1, POOLS_IMPORT, POOLS_MIRROR, POOLS_COPY };

#define VK_POOL_USAGE                                                                                                  \
    (VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |        \
     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |       \
     VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |                                  \
     VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT)

// ---- vk_pool.c
extern Import *g_pool_imp;     // sorted by lo; entries move when one is added or freed (never keep a pointer unlocked)
extern uint32_t g_pool_nimp;
extern PlatMutex g_pool_lock;  // the table (guest threads add, the replay thread looks up, the helper imports)
extern int g_pool_mode;        // POOLS_*: decided at the back end's first pool
Import *vk_pool_find(const uint8_t *host);   // the live import holding host
void vk_pool_barrier(VkCommandBuffer cb, int after);   // before (0) or after (1) the copies of a job's start
int vk_pool_import_range(uint8_t *lo, uint64_t size, VkBuffer *buf, VkDeviceMemory *mem);   // 0: refused (logged)
void vk_pool_count_failed(void);   // a pool that could not be imported (any thread)

// ---- vk_pool_lazy.c: imports not made when the pool was (vk-memory.md#lazy-import)
void vk_pool_lazy_start(void);     // the back end's first pool: the last start's counts cleared
int vk_pool_lazy_mode(void);       // vk-pools-lazy, read at the first pool of a start
void vk_pool_lazy_made(int imp, uint64_t bytes);   // a pool made, not imported then (IMP_LAZY, IMP_STAGED, IMP_QUEUED)
void vk_pool_lazy_dropped(void);   // a pool finalized while it waited for the helper
// A thread waits for m's import in progress (IMP_BUSY). Returns with the lock held; m is stale afterwards.
void vk_pool_wait_import(Import *m);
// m imported now, by the helper (helper 1) or at its first use. Returns with the lock held; m is stale afterwards.
void vk_pool_import_now(Import *m, int helper);
void vk_pool_lazy_release(void);   // the end: a self-test's hold lifted (takes the lock; before the helper is joined)
void vk_pool_lazy_end(void);       // the end of the run's lines; vk-pools-lazy read again at the next start

// ---- vk_pool_copy.c: copy mode (vk-memory.md#copy-mode)
void vk_pool_copy_start(void);
int vk_pool_copy_make(uint8_t *lo, uint64_t size, VkBuf *b);   // the pool's own device buffer; 0: none (logged)
void vk_pool_copy_wrote(uint8_t *host, uint64_t n);   // a range the job being recorded writes (replay thread)
void vk_pool_copy_up(VkCommandBuffer cb, VkArena *arena);   // a job's start: the pages the CPU wrote go up
void vk_pool_copy_counts(uint64_t *up, uint64_t *back);     // bytes uploaded, bytes written back
void vk_pool_copy_end(uint32_t copies);   // the end line (copy mode only) and the lists freed

// ---- vk_pool_small.c: small results in copies of ours (vk-backend.md#frame-overlap)
void vk_pool_small_begin(uint64_t job);   // a job's start, g_pool_lock not held
int vk_pool_small_use(const uint8_t *host, uint64_t n, VkSpan *out);
VkHoldWhy vk_pool_small_wrote(uint8_t *host, uint64_t n);   // WHY_NONE: the job need not be held for it
void vk_pool_small_mixed(const uint8_t *host, uint64_t n);
void vk_pool_small_up(VkCommandBuffer cb, VkArena *arena);
void vk_pool_small_drop(const uint8_t *lo, const uint8_t *hi);
void vk_pool_small_destroy(void);
