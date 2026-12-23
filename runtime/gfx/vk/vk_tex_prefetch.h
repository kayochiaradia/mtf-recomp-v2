// Textures prepared ahead of their first draw (--vk-tex-prefetch 1): queued when the game registers them, their
// contents prepared by helper threads (ASTC decoded, the others unswizzled), their images made and filled by the replay
// thread a little at each submission.
// doc: docs/dev/reference/vk-formats.md#prepared-ahead
#pragma once
#include <stdint.h>

#include "vk_int.h"

// The back end's start: reads vk-tex-prefetch and the device's memory for the budgets; no thread is started (the
// first texture queued starts the helpers). The end: helpers joined, held bytes given back, the counts logged.
void vk_tex_prefetch_start(void);
void vk_tex_prefetch_stop(void);

// Guest threads (the front end's calls, through vk_backend.c).
void vk_tex_prefetch_registered(uint32_t id, const NvnTexView *v);   // nvnTexturePoolRegisterTexture
// A new view can announce a small depth target before its first use. A helper binds an empty image.
// The replay thread takes ownership only if its ordinary creation parameters match exactly. stored: the view's storage
// already has an image (counted: a hint its own storage will not take).
void vk_tex_prefetch_depth(const NvnTexView *v, int stored);
int vk_tex_take_depth(const VkImageCreateInfo *ci, VkImage *image, VkAlloc *memory);
// A pool made (noted) or finalized: its textures leave the queue; a thread reading its memory for one (a helper, or
// the replay thread making an image ahead) is waited for, so the game frees nothing that is being read. Textures in
// a virtual pool are not queued (its pages move), so a mapping change needs nothing here.
void vk_tex_prefetch_pool(const GfxPool *p, int alive);

// Replay thread.
void vk_tex_prefetch_job(VkCommandBuffer cb, VkArena *arena, uint64_t seq);   // a submission's start: images made ahead
void vk_tex_prefetch_present(void);          // a present recorded: the next present's budget
void vk_tex_prefetch_gpu_wrote(uint64_t gpu, uint64_t size);   // a GPU write recorded there (vk_pool_wrote)
void vk_tex_prefetch_host_wrote(uint64_t gpu, uint64_t size);  // any thread: the host wrote there (be->host_write)
// A first use of a storage (vk_tex_prepare of a new image): the contents a helper prepared for it, or NULL (an
// entry still queued or being prepared is given up: the first use reads memory as without this option). *hash and
// *nchunks: the chunk hashes of the memory they came from (CPU-visible pools; NULL otherwise). Hand the contents back
// with vk_tex_prefetch_release.
const uint8_t *vk_tex_prefetch_take(uint64_t gpu, const NvnTexDesc *d, const NvnLayout *L, const uint64_t **hash,
                                    uint32_t *nchunks, void **handle);
void vk_tex_prefetch_release(void *handle, int used);   // used 0: the memory had changed since (counted)

// What the run did (any thread; after the end: the last start's). doc: docs/dev/reference/vk-formats.md#prepared-ahead
typedef struct {
    uint64_t registered, queued, astc, other;   // registrations; storages queued, of them ASTC and other compressed
    uint64_t skip_uncompressed, skip_flags, skip_kind, skip_memory;   // not queued: why
    uint64_t prepared, prepared_bytes, helper_ns;     // contents prepared by the helpers (bytes as the images take them)
    uint64_t adopted, adopted_bytes, largest_job;     // images made ahead (bytes uploaded, source sizes as upload_mib)
    uint64_t taken, first_use_before;                 // contents taken at a first use; storages used before ready
    uint64_t changed, writes;                         // prepared again: memory changed; GPU or host writes into one
    uint64_t dropped_pool, dropped_old, dropped_old_bytes;   // given up: pool finalized; not made within N presents
    uint64_t held, held_max, cap;                     // prepared bytes waiting now, at most, and the cap
    uint64_t cap_waits, vram_paused, budget_stops;    // helper waits at the cap; presents paused (VRAM); budget ends
    uint64_t pool_waits, pool_wait_ns;                // finalizes that waited for a reader
    uint64_t helpers;                                 // helper threads started
    uint64_t depth_queued, depth_made, depth_taken, depth_missed, depth_expired, depth_failed, depth_stored;
    uint64_t depth_no_room, depth_no_vram;   // of depth_failed: the reserve's cap was used up; past the GPU's budget
    uint64_t depth_held, depth_peak;
} VkTexPrefetchCounts;
void vk_tex_prefetch_counts(VkTexPrefetchCounts *out);

// Self-tests. Budgets: 0 keeps the computed one; vram_permille: the share of the budget above which nothing is made
// ahead (0 keeps 700); drop_after: presents a prepared texture waits before it is given up (0 keeps 1800).
typedef struct { uint64_t ns, bytes, cap; uint32_t vram_permille, drop_after; int stop_adopting, hold_depth; } VkTexPrefetchTest;
void vk_tex_prefetch_test_set(const VkTexPrefetchTest *t);
// The helper that prepared the texture at gpu stops before it publishes it, until a thread waits for that texture (a
// finalize) or the hold is lifted (0). held: 1 once a helper stopped there (within timeout).
void vk_tex_prefetch_test_hold(uint64_t gpu);
int vk_tex_prefetch_test_held(uint64_t timeout_ns);
int vk_tex_prefetch_idle(uint64_t timeout_ns);   // 1 when no texture waits for a helper and none is being prepared
