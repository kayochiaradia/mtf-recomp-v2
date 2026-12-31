// The Vulkan back end's parts and what each gives the others. doc: docs/dev/reference/vk-backend.md
//
// Owners (each part's state lives in its file; the lock order is in runtime/gfx/README.md):
//   vk_ctx.c     the instance, the device, the queue and the capability table's results (VkCtx g_vk)
//   vk_caps.c    the capability table: what the back end needs, what it can use, the fallback of each
//   vk_mem.c     device memory blocks and the per-submission upload arenas
//   vk_pool.c    the game's memory pools as Vulkan buffers (imported host memory, or a copy)
//   vk_pool_import.c the helper thread that imports pools in the background (vk-pools-lazy 2; vk_pool_import.h)
//   vk_format.c  NVN formats as Vulkan formats
//   vk_tex.c     images and views for interned texture views; uploads from and reads back to guest memory
//   vk_tex_prefetch.c textures prepared ahead of their first draw (vk-tex-prefetch 1; vk_tex_prefetch.h)
//   vk_swz.c     the block-linear order of the Switch 2's textures (CPU side)
//   vk_sampler.c sampler states as VkSamplers
//   vk_shader.c  translated shaders by key (SPIR-V + interface description), and translation of missing ones
//   vk_state.c   NVN state objects (the driver's own bit layout) as pipeline state
//   vk_pipe.c    pipelines, their keys and the on-disk pipeline cache
//   vk_exec*.c   the replay of a resolved command stream into a command buffer (replay thread)
//   vk_sync.c    the job queue, the replay and completion threads, fences
//   vk_present.c the window, the swapchain, the present thread, screenshots
//   vk_backend.c the GfxBackend over all of it
#pragma once
// Vulkan's structures are initialized with their sType and the fields a call sets; the rest are zero on purpose.
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#include <stddef.h>
#include <stdint.h>

#include "base/log.h"
#include "dispatch.h"
#include "nvn/gfx_backend.h"
#include "platform/platform.h"
#include "vk_backend.h"
#include "vk_load.h"

// ---- capabilities (vk_caps.c). One row per thing the back end relies on; every optional row has a fallback.
enum { VK_LAT_OWN, VK_LAT_REFLEX, VK_LAT_ANTI };
int vk_latency_pick(uint32_t vendor, uint32_t nv_revision, int ids, int amd_feature);
typedef struct VkCaps {
    uint32_t api;                     // the device's Vulkan version
    int discrete, integrated;         // VkPhysicalDeviceType
    int fsr_matrix, fsr_matrix_fp8, fsr_derivatives;   // advertised optional compute features for AMD's providers
    int fsr_storage;                  // typed RGBA16 UNORM storage image
    int latency;
    int ngx_candidate;                // vendor eligibility only; NGX probes the selected device
    int host_import;                  // VK_EXT_external_memory_host: pools are imported, not copied
    uint32_t max_push_descriptors;    // VK_KHR_push_descriptor, zero when unavailable
    int fast_link;                    // VK_EXT_graphics_pipeline_library with fast linking
    int cache_control;                // restore optional libraries without compiling on a cache miss
    uint64_t import_align;            // minImportedHostPointerAlignment
    int depth_clip_control;           // VK_EXT_depth_clip_control: NVN's -1..1 depth without a shader rewrite
    int custom_border;                // VK_EXT_custom_border_color (customBorderColorWithoutFormat)
    int robust2;                      // VK_EXT_robustness2: robustBufferAccess2 (reads past a range give 0)
    int null_descriptor;              // VK_EXT_robustness2 nullDescriptor
    int index_u8;                     // VK_EXT/KHR_index_type_uint8
    int multi_draw_indirect;          // multiDrawIndirect: several indirect records in one command
    int indirect_first_instance;      // drawIndirectFirstInstance: an indirect record's base instance may be non-zero
    int draw_indirect_count;          // drawIndirectCount (Vulkan 1.2): the number of draws from GPU memory
    int device_fault;                 // VK_EXT_device_fault: the driver's report when the GPU is lost
    int fault_binary;                 // ... with the vendor's binary dump (NVIDIA: an Aftermath crash dump)
    int nv_diag;                      // VK_NV_device_diagnostics_config (used with --vk-serial only)
    int swapchain;                    // VK_KHR_swapchain (with a window)
    int memory_budget;                // VK_EXT_memory_budget: the driver's usage and budget per memory heap
    int memory_priority;              // VK_EXT_memory_priority: a block says how long it stays in full video memory
    int memory_pageable;              // ... and VK_EXT_pageable_device_local_memory: it can say otherwise later
    int r11_blit_dst;                 // can blit directly to B10G11R11_UFLOAT_PACK32
    int d24s8, x8d24;                 // packed 24-bit depth formats usable as attachments and sampled
    int depth_blit;                   // the scene's depth format (d24s8's choice) blits both ways (vk_scale.c)
    int geometry, tess, float64, int64, int16, aniso, depth_bounds, wide_lines, logic_op, dual_src;
    int bc;                           // textureCompressionBC
    int storage_read_wo_format, storage_write_wo_format;   // shaderStorageImageRead/WriteWithoutFormat (one each)
    int subgroup_ctl, full_subgroups, quad_all_stages;
    uint32_t max_compute_subgroups;
    uint32_t subgroup_size, subgroup_min, subgroup_max, subgroup_req_stages, subgroup_ops, subgroup_stages;
    int demote, debug_utils, validation;
    int draw_params, output_layer, output_viewport;   // Vulkan 1.1 / 1.2 shader features
    VkPhysicalDeviceFeatures feat;    // the 1.0 features, for shader needs named after them
    VkPhysicalDeviceLimits limits;
} VkCaps;

// ---- the context (vk_ctx.c)
typedef struct VkCtx {
    VkInstance inst;
    VkPhysicalDevice pd;
    VkDevice dev;
    VkQueue queue;
    VkQueue present_queue;   // owned by vk-present if different from queue
    uint32_t qfam;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceDriverProperties driver;
    VkPhysicalDeviceMemoryProperties memp;
    VkCaps caps;
    VkDebugUtilsMessengerEXT messenger;
    uint64_t validation_messages;     // errors and warnings the validation layer reported
    int surface_caps2;
    int windowed;                     // the instance has the surface extensions
} VkCtx;
extern VkCtx g_vk;

typedef struct {
    int window;                       // a window will be opened (surface extensions on the instance)
    int validation;                   // Khronos validation layer (vk-validation)
    int device_index;                 // -1: automatic; else the index in vkEnumeratePhysicalDevices
    int probe_dlss;                   // look for DLSS (NGX's extensions): the game's back end, whatever upscaler chose
    int probe_fsr;                    // request advertised FidelityFX compute features on the optional path, likewise
    int probe_xess;                   // Intel reports its own Vulkan extensions and features
    int menu_engines;                 // match the active adapter before probing optional device libraries
} VkCtxOptions;
// Creates the instance and the device. 0 with why filled (naming what the GPU or the PC lacks) when it cannot.
int vk_ctx_init(const VkCtxOptions *o, char *why, unsigned cap);
void vk_ctx_destroy(void);
// Graphics menu capabilities from the active device and asynchronous probes (vk_upscale.c).
void vk_upscale_settings(void);
const char *vk_upscale_auto(uint32_t vendor);
int vk_upscale_allowed(uint32_t vendor, const char *name);
// The menu's kept size answers of an engine (GfxUpscaler) forgotten: its session stopped, the next one asks afresh.
void vk_upscale_forget(int engine);
// Logs the devices of this PC (name, type, API, driver), with the index vk-device takes. Returns their number.
int vk_ctx_list_devices(void);
// A failed call that leaves no way on: logs what and where, then ends the run (device lost writes the breadcrumbs).
#define VK_CHECK(call)                                                                                                 \
    do {                                                                                                               \
        VkResult vr_ = (call);                                                                                         \
        if (vr_ != VK_SUCCESS) vk_die(vr_, #call, __FILE__, __LINE__);                                                 \
    } while (0)
void vk_die(VkResult r, const char *what, const char *file, int line) __attribute__((noreturn));
VkResult vk_submit(VkQueue queue, const VkSubmitInfo2 *sub, VkFence fence);   // vkQueueSubmit2, tried again while memory is short
void vk_name(VkObjectType t, uint64_t h, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

// The capability table (vk_caps.c): probe the physical device, fill caps; 0 with why when a required row fails.
int vk_caps_probe(VkPhysicalDevice pd, VkCaps *caps, char *why, unsigned cap);
void vk_caps_log(const VkCaps *caps);
// The device extensions and the feature chain to enable for caps (pointers into static storage).
void vk_caps_device_setup(VkPhysicalDevice pd, const VkCaps *caps, int fsr, const char ***ext, uint32_t *n_ext, void **features);
// 1 when a shader's "needs" entry (sm86-interface.md#needs) holds on this device for a stage (VkShaderStageFlagBits).
int vk_caps_need(const VkCaps *caps, const char *need, uint32_t stage);
typedef enum { WARP_UNAVAILABLE, WARP_NATIVE, WARP_PIN_32 } VkWarpMode;
VkWarpMode vk_caps_warp_mode(const VkCaps *caps, uint32_t stage, const uint32_t workgroup[3]);
// A compute program's workgroup (its local size and shared bytes) against the device's compute limits: 1 fits, else 0
// with the reason in why (vk-caps.md#shader-needs).
int vk_caps_compute_fits(const VkCaps *caps, const uint32_t workgroup[3], uint32_t shared_bytes, char *why, size_t cap);

// ---- memory (vk_mem.c)
typedef struct {
    VkDeviceMemory mem;
    VkDeviceSize off, size;
    void *map;
    uint32_t block;
    uint32_t type;   // its memory type
    int target;      // of its own at the render targets' priority (vk-memory.md#priorities)
    int row;         // its row of the memory account (base/mem_account.h)
} VkAlloc;
// Memory for reqs with the wanted properties (falling back to any allowed type for want_any); 0 when none is left.
int vk_mem_alloc(const VkMemoryRequirements *reqs, VkMemoryPropertyFlags want, VkAlloc *out, const char *what);
// Device-local memory for an image made with usage: one the GPU draws into gets a block that keeps its place when video
// memory is full (vk-memory.md#priorities).
int vk_mem_alloc_image(const VkMemoryRequirements *reqs, VkImageUsageFlags usage, VkAlloc *out, const char *what);
// The same, waiting while the system is short of memory (--mem-wait) and giving spare upload memory back meanwhile.
int vk_mem_alloc_image_wait(const VkMemoryRequirements *reqs, VkImageUsageFlags usage, VkAlloc *out, const char *what);
// Existing device-local space only, never a new block.
int vk_mem_try_image(const VkMemoryRequirements *reqs, VkImageUsageFlags usage, VkAlloc *out);
int vk_mem_is_target(VkImageUsageFlags usage);   // 1: a colour or depth attachment
// What the driver's vkAllocateMemory calls cost (vk-memory.md#device-memory), those during a match also apart.
typedef struct { uint64_t n, failed, ns, max_ns, match_n, match_ns, match_max_ns; } VkMemTimes;
void vk_mem_time_add(VkMemTimes *t, uint64_t ns, int ok, int in_match);
VkMemTimes vk_mem_times(void);   // the run's so far
void vk_mem_free(VkAlloc *a);
int vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want);   // -1 none
uint64_t vk_mem_device_bytes(void);                         // device-local bytes the back end holds
// The memory account's rows of device memory, and what the driver says of each heap (VK_EXT_memory_budget).
// doc: docs/dev/reference/memory-budget.md#gpu-memory
void vk_mem_account_start(void);
// The driver's usage and budget of each heap now (0 without VK_EXT_memory_budget); returns the heap count.
uint32_t vk_mem_budget(uint64_t usage[VK_MAX_MEMORY_HEAPS], uint64_t budget[VK_MAX_MEMORY_HEAPS]);
void vk_mem_stats_log(void);
void vk_mem_destroy(void);   // after every other part was destroyed
int vk_mem_consistent(int *most);   // 1: every block's free ranges and allocations add up to it (self-tests)
// A buffer with its own memory (host-visible ones mapped).
typedef struct { VkBuffer buf; VkAlloc a; VkDeviceSize size; } VkBuf;
int vk_buf_make(VkBuf *b, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags want, const char *what);
void vk_buf_free(VkBuf *b);
// Upload arena: host-visible memory for one submission's data (banks, staging), handed back when it completes.
typedef struct VkArenaChunk VkArenaChunk;
typedef struct {
    VkArenaChunk *chunks;
    int local;   // banks the GPU reads per draw: device-local host-visible memory first (vk_mem.c chunk_make)
} VkArena;
// Room for n bytes aligned to align: the host pointer, and the buffer and offset the GPU reads it at.
void *vk_arena_get(VkArena *a, VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off);
void vk_arena_reset(VkArena *a, uint64_t now);   // the GPU is done with this arena, at this monotonic time (ns)
void vk_arena_free(VkArena *a);

// ---- pools (vk_pool.c): guest memory as buffers
// What keeps a recorded job on the game's own memory until the GPU has run it (0: nothing does, its bytes are copied).
// doc: docs/dev/reference/vk-backend.md#frame-overlap
enum { VK_HOLD_READ = 1, VK_HOLD_WRITE = 2, VK_HOLD_FILL = 4, VK_HOLD_MODE = 8, VK_HOLD_KINDS = 4 };
typedef struct { VkBuffer buf; VkDeviceSize off; uint8_t *host; uint64_t avail; } VkSpan;
void vk_pool_made(const GfxPool *p);
void vk_pool_gone(const GfxPool *p);
void vk_pool_mapped(const GfxMap *m);
// The buffer and offset holding GPU address gpu, with at least size bytes after it contiguous (size 0: any). 0 when
// no pool holds it (the caller logs and uses the zero buffer).
int vk_pool_span(uint64_t gpu, uint64_t size, VkSpan *out);
int vk_pool_read(uint64_t gpu, uint64_t size, VkSpan *out);   // the same for a binding that only reads (a mirror)
uint64_t vk_pool_small_results(void);   // those of the last run that came back
int vk_pool_source(uint64_t gpu, uint64_t size, VkSpan *out);   // the source of a copy command: not written
unsigned vk_pool_holds(void);   // VK_HOLD_* of the job just recorded, and cleared (replay thread)
void vk_pool_wrote(uint64_t gpu, uint64_t size);   // a GPU write recorded there: reads of it use the import from now
// A present job's start (replay thread): --vk-mirror-ahead's bounded mirror fills (vk-memory.md#mirror-ahead).
void vk_pool_present(VkCommandBuffer cb, VkArena *arena);
void vk_pool_sync(VkCommandBuffer cb, VkArena *arena);   // a job's start: mirrors or copies brought up to date
// A submission's recording starts (replay thread): 1 when its mirrors are brought up to date after the recording,
// in a command buffer submitted before the job's (vk_pool_sync_used; vk-memory.md#mirror-refresh).
int vk_pool_job_begin(VkArena *banks, uint64_t job);
int vk_pool_can_submit(void);   // per-use refresh and no CPU-visible buffer writes so far
uint64_t vk_pool_read_reuses(void);   // replay thread, accumulated across jobs
void vk_pool_sync_used(VkCommandBuffer pre, VkArena *arena);   // refresh the mirrors used by the recorded job
struct VkJob;
void vk_pool_job_end(VkCommandBuffer cb, struct VkJob *j);   // copy mode: the job's GPU writes back (vk-memory.md#copy-mode)
void vk_pool_small_end(VkCommandBuffer cb, struct VkJob *j);   // a job's end: its small results to staging (vk_pool_small.c)
void vk_pool_small_back(uint8_t *host, const uint8_t *from, uint32_t n, uint64_t job);   // completion thread
// The last run's (self-tests): mode 0 in place, 1 mirrors, 2 copies; bytes copied into mirrors or uploaded to copies;
// bytes written back (copies).
void vk_pool_counts(int *mode, uint64_t *mirrors_made, uint64_t *bytes_copied, uint64_t *bytes_back);
// --vk-mirror-ahead's counts (self-tests, the end line): presents seen, mirrors made, read through the mirror since,
// bytes copied at presents, bytes of unfinished mirrors copied whole at a first read, bytes made and not read yet,
// presents that did nothing because the import helper had a pool to import.
typedef struct { uint64_t presents, made, used, copied, tail, unread, held; } VkPoolAhead;
void vk_pool_ahead_counts(VkPoolAhead *out);
void vk_pool_test_ahead_budget(uint64_t bytes);   // self-tests: a present's byte budget (0: the default)
uint64_t vk_pool_mirrors_early(void);   // the last run's mirrors made as their first job was recorded (vk-mirror-early)
void vk_pool_gc(uint64_t completed);   // frees the buffers of finalized pools the GPU no longer uses
VkBuffer vk_pool_zero(VkDeviceSize *size);   // a buffer of zeros for absent bindings
uint64_t vk_pool_serial(uint64_t gpu);   // the serial of the live pool whose memory backs gpu; 0 none
int vk_pool_never_written(const uint8_t *host, uint64_t n);   // 1: nobody wrote these bytes, so they are zero; 0: not known
int vk_pool_texture_clean(const uint8_t *host, uint64_t n, uint64_t serial, uint64_t *stamp);
void vk_pool_account_start(void);         // the memory account's pool rows (memory-budget.md#host-ram)
int vk_job_records_row(void);             // the account's row of submissions' records (vk_backend.c)
int vk_pool_flags(uint64_t gpu);    // NVNmemoryPoolFlags of the pool whose memory backs gpu; -1 none
void vk_pool_destroy(void);

// ---- formats (vk_format.c)
enum { VKF_COLOR = 1, VKF_DEPTH = 2, VKF_STENCIL = 4, VKF_COMPRESSED = 8, VKF_INT = 16, VKF_SRGB = 32 };
typedef struct {
    VkFormat vk;           // VK_FORMAT_UNDEFINED: not mapped
    uint16_t flags;        // VKF_*
    uint8_t bpb, bw, bh;   // bytes per block, block size
    VkFormat vertex;       // the format as a vertex attribute (scaled kinds), or 0
} VkFmt;
const VkFmt *vk_format(int nvn);    // every NVN format has an entry (vk UNDEFINED for unknown ones)
const char *vk_format_name(int nvn);
// The format the device can use for this NVN format as an image (depth fallbacks), and whether it is substituted.
VkFormat vk_format_image(int nvn, int *substituted);
VkImageUsageFlags vk_format_usage(VkFormat f, const VkFmt *fmt, int *storage_ok);
VkFormat vk_format_device(VkFormat table_format, int *substituted);   // the same for a format of the table
int vk_format_int_kind(VkFormat f);   // 1: an unsigned integer format, 2: a signed one, 0: any other
VkImageAspectFlags vk_format_aspect(int nvn);

// ---- block-linear order (vk_swz.c)
typedef struct {
    uint32_t w, h, d;      // the level's size in blocks
    uint32_t bpb;          // bytes per block
    uint32_t tile_h, tile_d;   // log2 GOBs per block in y, z
    int x1_order;          // the Tegra X1 order inside a GOB (device flag 0x10000); else the Switch 2's own
} VkSwz;
// Copies a level between block-linear storage (src) and packed rows (dst rows of row bytes, images of img bytes).
void vk_swz_unpack(const VkSwz *s, const uint8_t *src, uint64_t src_avail, uint8_t *dst, uint64_t row, uint64_t img);
void vk_swz_pack(const VkSwz *s, uint8_t *dst, uint64_t dst_avail, const uint8_t *src, uint64_t row, uint64_t img);
uint64_t vk_swz_level_bytes(const VkSwz *s);   // storage bytes of the level

// ---- textures (vk_tex.c)
typedef struct VkTex VkTex;
typedef struct {
    VkTex *tex;
    VkImageView view;       // for sampling or storage, with the NVN view's format and swizzle
    VkImage image;
    VkFormat format;        // the view's
    VkImageAspectFlags aspect;
    uint32_t width, height, layers, base_level, levels, base_layer;
    VkImageUsageFlags copy_2d;  // usable roles of a single-level, single-layer 2D copy view
    uint8_t samples, depth, stencil, integer, image_3d, shadow_hd;
    VkComponentMapping components;
    VkImageViewType type;
} VkTexView;
VkImage vk_tex_blit_image(VkCommandBuffer cb, const VkTexView *v);
VkImage vk_tex_blit_source(VkCommandBuffer cb, const VkTexView *v, VkImageSubresourceLayers layers,
                           VkOffset3D at, VkExtent3D extent);
void vk_tex_note_view(uint32_t id, const NvnTexView *v);
// The image and a view of texture view id for a use: type is the shader's ("sampler2D", "image2DArray", ...) or NULL
// for a render target or a copy (one level, one layer, identity swizzle). NULL when it cannot be made (logged once).
// Creates objects only; contents come with vk_tex_prepare, outside a render pass.
const VkTexView *vk_tex_view(uint32_t id, const char *type, const char *what);
// 1 when t's image must be filled from guest memory before the GPU uses it (new, or the memory changed: checked once
// a frame for textures in CPU-visible pools the GPU never wrote).
int vk_tex_stale(VkTex *t);
// Records the upload of t's contents from guest memory (or its first layout change): outside a render pass.
// A contiguous source is borrowed. For a paged source the caller frees owned after consuming the bytes.
typedef struct {
    const uint8_t *data;
    uint8_t *owned;
    uint64_t size;
    int zero;
} VkTexSource;
VkTexSource vk_tex_source(uint64_t gpu, uint64_t size, int check_zero);
void vk_tex_prepare(VkCommandBuffer cb, VkTex *t, VkArena *arena);
int vk_tex_first_clear(VkCommandBuffer cb, const VkTexView *view, uint32_t layers);
int vk_tex_astc_decoded(int nvn_format);          // an ASTC format the device cannot sample: decoded to RGBA8
int vk_tex_is_written(const VkTex *t);
void vk_tex_written(VkTex *t);                    // the GPU wrote it: its image holds the texture from now on
// The light replay's state of t (vk_light_rule.h; replay thread only): what the game drew into it step by step, what
// the replay left out. Never NULL for a texture.
struct LightTarget *vk_tex_light(VkTex *t);
void vk_tex_mark_presented(VkTex *t);             // the window showed it (replay thread): a picture of the window
void vk_tex_host_write(uint64_t gpu, uint64_t size);   // the host wrote this pool memory (a movie picture)
void vk_tex_frame(uint64_t seq);                  // a job's recording starts: CPU-visible textures are checked again
// A GPU write into memory through a buffer (copies, clears, updates) in job seq: textures read from that memory are
// read again once the job completed.
void vk_tex_buffer_written(uint64_t gpu, uint64_t size, uint64_t seq);
void vk_tex_explain(const VkTex *t, char *out, size_t n);   // where its contents come from (the frame trace)
// Texels between the caller's memory and the image (ReadTexels / WriteTexels): synchronous, run on the replay thread.
void vk_tex_read_texels(const GfxTexels *t);
void vk_tex_write_texels(const GfxTexels *t);
// A view of a 1x1 image of zeros of the type, for bindings with no texture.
const VkTexView *vk_tex_dummy(const char *type);
void vk_tex_stats_log(void);
void vk_tex_account_start(void);    // the memory account's texture rows (memory-budget.md#gpu-memory)
void vk_tex_destroy(void);
void vk_tex_set_gob_order(int x1);
// Replay thread, between jobs: the images whose storage starts in [gpu, gpu + size) leave the tables (their view ids'
// entries forget them; a later use makes a new image from memory). Returns them linked, their image count and memory
// added to *n and *bytes; the GPU may still be using them.
VkTex *vk_tex_detach(uint64_t gpu, uint64_t size, int overlaps, uint32_t *n, uint64_t *bytes);
void vk_tex_free(VkTex *list);      // detached images the GPU no longer uses: destroyed, their memory given back
// Contents made ahead (vk_tex_prefetch.c). doc: docs/dev/reference/vk-formats.md#prepared-ahead
enum { VK_TEX_HASH_CHUNK = 65536 };   // the CPU-write check hashes storage in chunks of this many bytes
uint32_t vk_tex_hash_chunks(const uint8_t *mem, uint64_t n, uint64_t *out);   // n bytes' chunk hashes; their count
uint64_t vk_tex_contents_size(const NvnTexView *v);   // the bytes vk_tex_contents writes for v (any thread)
// v's contents as its image takes them, from avail bytes of its memory at mem (any thread): what vk_tex_prepare
// uploads. stop(ctx), asked between pieces, ends it early (returns 0); 1 when out holds them all.
int vk_tex_contents(const NvnTexView *v, const uint8_t *mem, uint64_t avail, uint8_t *out, int (*stop)(void *), void *ctx);
// Replay thread: v's image made before its first use and filled from contents (hash: the chunk hashes of the memory
// they came from). 1 made, 0 already made, -1 cannot be; *bytes uploaded.
int vk_tex_adopt(VkCommandBuffer cb, VkArena *ar, const NvnTexView *v, const uint8_t *contents, const uint64_t *hash,
                 uint32_t nchunks, uint64_t *bytes);
void vk_tex_mark_undrawn(uint64_t gpu, uint64_t size, uint64_t seq);   // a GPU write into images made ahead, unused yet
// Images made ahead: used since, memory changed before their first use, never used (freed or still held).
void vk_tex_prefetched_counts(uint64_t *drawn, uint64_t *changed, uint64_t *never_drawn);

// ---- textures given back with their pool (vk_tex_gc.c) doc: docs/dev/reference/vk-memory.md#textures-given-back
void vk_tex_gc_start(void);         // a back end starts: reads tex-release, forgets the last one's pools
void vk_tex_gc_pool(const GfxPool *p, int alive);   // guest thread: record the pool change in stream order
// 1 when an image may be made for a storage at gpu: a live pool holds it (always 1 with tex-release 0). Counts and logs
// (once) a refusal when what names a use. NULL checks the remaining owners during a release.
int vk_tex_gc_storage_live(uint64_t gpu, uint32_t id, const char *what);
void vk_tex_gc(uint64_t completed);   // completion thread: destroys what jobs up to completed no longer use
// Images given back so far, their memory, and what waits for the GPU (self-tests, the end of the run's log).
void vk_tex_gc_counts(uint64_t *images, uint64_t *bytes, uint64_t *pending_bytes);
void vk_tex_gc_stats_log(void);
void vk_tex_gc_destroy(void);       // the end: whatever still waits (the GPU is idle)

// ---- samplers (vk_sampler.c)
int vk_texture_af(void);
int vk_shadow_hd(void);
VkSampler vk_sampler(uint32_t id, int shadow, int boost, float bias);   // bias: added to the state's own
void vk_sampler_describe(uint32_t id, char *out, size_t cap);   // the state's fields, for the trace
void vk_sampler_destroy(void);

// ---- shaders (vk_shader.c)
// VIEWPORT_FIX: the back end's own 16 vec4, each viewport's clip-space correction (vk-caps.md#viewport-limits)
enum { VKB_UNIFORM_BANK = 1, VKB_BANK_WORDS, VKB_STORAGE, VKB_TEXTURE, VKB_IMAGE, VKB_VIEWPORT_FIX };
typedef struct {
    uint8_t kind;           // VKB_*
    uint8_t bank;           // uniform/words: the bank; storage: the bank of the address (0); texture/image: handle's
    uint16_t binding;       // in the pipeline's set (the stage's range: renumbered at load)
    uint32_t byte;          // storage: the address's byte in the bank; texture/image: the handle's byte
    uint32_t bank_need;     // uniform: bytes the shader's fixed reads need (highest fixed offset + 16)
    uint8_t written, atomic, shadow, integer, uinteger, ms;
    char type[24];          // texture/image: the GLSL type ("sampler2DArrayShadow", "image2D", ...)
} VkBinding;
typedef struct VkShader {
    uint64_t id;            // the front end's id (gfx_shader); 0 on a translation
    uint64_t tid;           // its translation's number: one per key and stage, the same for every front-end shader
    struct VkShader *tr;    // a front-end shader's translation (whose module variants it uses); NULL on a translation
    int stage;              // NVN stage: VS 0, FS 1, GS 2, TCS 3, TES 4, CS 5
    char key[65];
    VkShaderModule module;  // NULL: not usable (missing says why)
    const char *missing;
    VkBinding *bind;
    int nbind;
    uint32_t inputs_mask;   // generic inputs read (vertex: the attributes)
    uint32_t outputs_mask;  // fragment: targets_mask (4 bits per colour target)
    int writes_depth, pin_warp32, kills, game_composite, scene_post, scene_copy;
    int gs_input;           // geometry: 0 points, 1 lines, 4 triangles (the translation's assumption); else -1
    int layer_is_viewport;  // geometry: a viewport mask's copy k goes to layer k as well (sm86-translator.md)
    uint32_t workgroup[3], shared_bytes;
    struct { uint8_t ubo, ssbo, tex, sep_tex, sep_smp, img, push_words; } cs;   // NVN2 compute bank-0 table
    const uint8_t *c1;      // bank 1: the shader's own constants (GfxShader's, kept by the front end), or NULL
    uint32_t c1_size;
    const uint8_t *control, *code;
    uint32_t control_size, code_size;
    uint32_t outputs_generic;   // vertex, tess_eval, geometry: the generics written
    int passthrough;            // geometry: a passthrough program (its interface is made per pipeline: vk_spirv.c)
    uint32_t *spv;              // every graphics stage but tess_control: the module's words, for pipeline variants
    size_t nspv;
    struct VkModVariant *var;   // the variants made (vk_shader_module)
    int nvar;
} VkShader;
// ---- pipeline variants of a module (vk_spirv.c): locations demoted to private variables (a passthrough geometry
// program's copies of generics the stage before does not write, a fragment program's inputs nothing writes and its
// outputs to targets that are not set), vertex inputs read as integers (an integer attribute format). init_in: a
// demoted input starts at (0, 0, 0, 1), as on the console (--vk-unwritten-inputs; 0: undefined, as before).
// doc: docs/dev/reference/vk-pipelines.md#module-variants
// Position changes apply at the last stage before rasterisation. Only the XY fix needs push constants.
enum { VK_POSITION_XY = 1, VK_POSITION_Z = 2 };
typedef struct { uint32_t demote_in, demote_out, uint_in, sint_in, init_in, fix_position; } VkSpirvChange;
uint32_t *vk_spirv_change(const uint32_t *w, size_t n, const VkSpirvChange *c, size_t *out_n, char *why, size_t cap);
// Apply one or both position changes at every vertex exit, after the interface changes.
uint32_t *vk_spirv_fix_position(const uint32_t *w, size_t n, unsigned fixes, size_t *out_n, char *why, size_t cap);
enum { VK_POSITION_FIX_BYTES = 16 };   // the pushed correction: one vec4 at offset 0
// The module of s with change c (the shader's own when c changes nothing; made once per change of its translation,
// under the translation's lock: any thread that makes pipelines).
VkShaderModule vk_shader_module(VkShader *s, const VkSpirvChange *c);
void vk_shader_note(const GfxShader *s);      // the front end made it (its bytes stay valid for the run)
// The usable shader of front-end shader id: loaded on first use (translated first on a dev machine); NULL while a
// translation runs or for an unknown id; a shader with module NULL cannot be used (missing says why, logged once).
VkShader *vk_shader_get(uint64_t id);
// The translation of key (64 hex digits) and stage, loaded ahead of any front-end shader with that key (any thread);
// NULL when it has no translation file yet, is refused, or key or stage are not valid. A front-end shader with that
// key made later adopts it. doc: docs/dev/reference/vk-shaders.md#translations-and-front-end-shaders
VkShader *vk_shader_by_key(const char *key, int stage);
VkShaderStageFlagBits vk_shader_vk_stage(int nvn_stage);
void vk_program_note(const GfxProgram *p, int alive);
int vk_program_get(uint64_t serial, uint32_t *mask, uint64_t shader[8]);   // 0 unknown program
void vk_shader_stats(uint64_t *loaded, uint64_t *translated, uint64_t *missing, uint64_t *translate_ns);
void vk_shader_stats_ahead(uint64_t *ahead, uint64_t *adopted);   // loaded by key ahead; front-end shaders adopting
void vk_shader_destroy(void);

// ---- NVN state objects (vk_state.c): the driver's bit layout, tools/survey/nvn_state_layout.py
enum { VKS_BLEND = 1, VKS_COLOR, VKS_DS, VKS_MS, VKS_POLY, VKS_VATTR, VKS_VSTREAM, VKS_SAMPLER };
enum {
    VKS_BLEND_TARGET = 1, VKS_BLEND_ADVANCED, VKS_BLEND_EQ, VKS_BLEND_EQ_A, VKS_BLEND_SRC, VKS_BLEND_DST,
    VKS_BLEND_SRC_A, VKS_BLEND_DST_A, VKS_COLOR_BLEND_MASK, VKS_COLOR_LOGIC_OP, VKS_COLOR_ALPHA_FUNC,
    VKS_DS_DEPTH_TEST, VKS_DS_DEPTH_WRITE, VKS_DS_STENCIL_TEST, VKS_DS_DEPTH_FUNC, VKS_DS_FRONT_FUNC,
    VKS_DS_FRONT_FAIL, VKS_DS_FRONT_PASS, VKS_DS_FRONT_DFAIL, VKS_DS_BACK_FUNC, VKS_DS_BACK_FAIL, VKS_DS_BACK_PASS,
    VKS_DS_BACK_DFAIL, VKS_MS_ENABLE, VKS_MS_A2C, VKS_MS_SAMPLES, VKS_MS_RASTER_SAMPLES, VKS_POLY_CULL,
    VKS_POLY_FRONT_CCW, VKS_POLY_MODE, VKS_POLY_OFFSET, VKS_VATTR_STREAM, VKS_VATTR_OFFSET, VKS_VATTR_FORMAT,
    VKS_VSTREAM_STRIDE, VKS_VSTREAM_DIVISOR, VKS_SMP_WRAP_S, VKS_SMP_WRAP_T, VKS_SMP_WRAP_R, VKS_SMP_REDUCTION,
    VKS_SMP_MIN, VKS_SMP_MAG, VKS_SMP_COMPARE_MODE, VKS_SMP_COMPARE_FUNC,
};
// A field of a state object's bytes (VKS_* field ids); fatal for an id without a row.
uint32_t vk_state_field(int field, const uint8_t *bytes);
VkBlendOp vk_state_blend_op(int nvn);
VkBlendFactor vk_state_blend_factor(int nvn);
VkCompareOp vk_state_compare(int nvn);
VkStencilOp vk_state_stencil_op(int nvn);
VkLogicOp vk_state_logic_op(int nvn);
VkPrimitiveTopology vk_state_topology(int nvn_prim, int *restart_ok);   // (VkPrimitiveTopology)-1: none in Vulkan
VkPrimitiveTopology vk_state_topology_class(VkPrimitiveTopology t);
VkFormat vk_state_vertex_format(int nvn_format);
VkSamplerAddressMode vk_state_wrap(int nvn, int *border, int *approx);
VkFilter vk_state_filter(int nvn_mag);
VkFilter vk_state_min_filter(int nvn, VkSamplerMipmapMode *mode, int *mip);

// ---- pipelines (vk_pipe.c)
typedef struct {
    uint64_t shader[5];            // VS FS GS TCS TES ids (0: none)
    uint32_t vattr[16];            // NVN vertex attribute state words of the locations the vertex shader reads
    uint32_t vinstance;            // streams read per instance
    uint32_t sample_mask;
    uint32_t color_fmt[8];         // VkFormat per target (0: none)
    uint32_t depth_fmt, stencil_fmt;
    uint32_t blend_enable;         // per target
    uint32_t channel_mask;         // 4 bits per target
    uint8_t blend[8][6];           // per target: src, dst, src_a, dst_a, eq, eq_a (NVN)
    uint8_t color_int;             // targets with an integer format (no blending)
    uint8_t topology_class;        // VkPrimitiveTopology of the draw's class (point/line/triangle list, patches)
    uint8_t samples, polygon_mode, patch_points, depth_clamp, a2c, depth_minus_one, logic_op;
    uint8_t vp_fix;                // the last stage before the rasteriser moves its position by viewport 0's correction,
                                   // pushed (a draw past the device's viewport limits: vk-caps.md#viewport-limits)
    uint8_t fxaa_off, pad;         // fxaa_off selects the scene sampler in the in-memory pipeline caches
    float point_size;
} VkGfxKey;
VkDescriptorType vk_pipe_desc_type(int kind);
unsigned vk_pipe_position_fixes(const VkGfxKey *k);
void vk_pipe_integer_attributes(const VkGfxKey *k, const VkShader *vs, VkSpirvChange *c);
VkPipeline vk_pipe_motion(const VkGfxKey *original, VkShader *vs, VkPipelineLayout layout, VkShaderModule vertex,
                          VkShaderModule fragment);
void vk_fxaa_set(int on);
int vk_aa_disabled(void);
int vk_fxaa_enabled(void);
// Whether the last picture presented went through the game's FXAA pass: the replay thread notes the pass, any reads.
void vk_fxaa_note(void);
void vk_fxaa_present(void);
int vk_fxaa_drawn(void);
int vk_fxaa_interface(const VkShader *fs);
void vk_fxaa_sizes(uint32_t width, uint32_t height, uint32_t out_w, uint32_t out_h);
int vk_fxaa_bypass(const VkGfxKey *key);
int vk_fxaa_candidate(const VkGfxKey *k, const VkShader *vs, const VkShader *fs);
VkShaderModule vk_fxaa_scene_module(void);
typedef struct VkPipe {
    struct VkMotionEntry *motion;  // first motion request, replay thread only
    VkPipeline pipe;               // NULL: could not be made (why logged once)
    VkPipelineLayout layout;
    VkDescriptorSetLayout set_layout;
    VkShader *stage[5];            // graphics: VS FS GS TCS TES; compute: stage[0]
    uint32_t nwrites;              // descriptors per set
    uint32_t streams;              // vertex streams read by this graphics pipeline, from its immutable key
    int push_descriptors;          // this layout uses VK_KHR_push_descriptor
    int court;                     // recognised court material, if any (vk_court.h)
    unsigned roles;                // FSHA pass hints, checked against the scene at the draw
    VkShaderStageFlags push;       // a vp_fix pipeline: the stage its viewport correction is pushed to (0: none)
} VkPipe;
// The vertex bindings of a draw that carry buffers (bit s: NVN stream s), and the one binding where an attribute
// without a format reads (0, 0, 0, 1): 16 where the device has more than 16, else the lowest free one; max_bindings
// itself when none is free (the caller says so: vk-caps.md#vertex-bindings).
uint32_t vk_state_used_streams(const VkGfxKey *k);
uint32_t vk_state_default_binding(uint32_t used_streams, uint32_t max_bindings);
// Sampler and depth state the device bounds (vk-caps.md#state-limits): a bias inside +-limit (NaN reads 0); depth
// bounds inside 0..1 (without VK_EXT_depth_range_unrestricted), the upper never below the lower.
float vk_state_lod_bias(float bias, float limit);
void vk_state_depth_bounds(const float in[2], float out[2]);
// The pipeline of a draw state: NULL while one of its shaders is being translated; pipe NULL when it cannot be made.
VkPipe *vk_pipe_graphics(const VkGfxKey *k);
VkPipe *vk_pipe_compute(VkShader *cs);
VkPipeline vk_pipe_post_compute(const VkComputePipelineCreateInfo *info);
void vk_pipe_cache_load(void);
void vk_pipe_cache_save_to(const char *path);   // the cache's data to another file
// The replay thread's pipelines: made there, failed, its time on them (making, or waiting for one made ahead).
void vk_pipe_stats(uint64_t *made, uint64_t *failed, uint64_t *ns, uint64_t *max_ns, uint64_t *cache_loaded);
void vk_pipe_destroy(void);
int vk_tex_image_info(const NvnTexView *v, VkImageCreateInfo *ci);   // the image v's storage gets (vk_tex.c); 0: none
uint64_t vk_hash64(const uint8_t *p, uint64_t n);   // a content hash (vk_tex.c)
int vk_pipe_cache_must_write(size_t n, size_t old_n, uint64_t hash, uint64_t old_hash);   // 1: other bytes than the file's
void vk_pipe_cache_test_add(void);        // self-tests: one creation the driver's cache did not hold
uint64_t vk_pipe_cache_misses(void);      // creations of this run the driver's cache did not hold
void vk_pipe_saver_quiet(uint64_t ns);   // self-tests: the saver's quiet time (default 5 s)
uint64_t vk_pipe_saves(void);            // saves of the cache during the run, by the saver
enum { VK_STAGE_BINDINGS = 64 };   // bindings a stage may have in the pipeline's set (its own, renumbered)

// ---- the interface of a translation: what its description says, read once from the JSON (vk_shader.c) or from the
// pack's binary record (vk_shader_pack.c), then checked and applied to the VkShader by one function.
// doc: docs/dev/reference/vk-shaders.md#the-pack
enum { VK_IFACE_NEEDS = 256, VK_IFACE_REFUSE = 96 };
typedef struct VkIface {
    uint32_t format, outputs_mask, inputs_mask, outputs_generic, shared_bytes, workgroup[3];
    int stage;                       // the NVN stage the description names; -1 a name this back end does not know
    int nbind;                       // bindings the description has; bind[] holds them when 64 or fewer and none is refused
    int writes_depth, kills, layer_is_viewport, passthrough, gs_input;   // gs_input: 0 points, 1 lines, 4 else; -1 none
    VkBinding bind[VK_STAGE_BINDINGS];
    char needs[VK_IFACE_NEEDS];      // the needs' names, each ended by a NUL
    char refuse[VK_IFACE_REFUSE];    // why a binding is refused ("" none)
} VkIface;

// ---- the pack of a shader folder (vk_shader_pack.c): <folder>/shaders.pack, written by tools/shaders/pack.py
typedef struct { uint8_t key[5][32]; uint16_t uint_inputs, roles; } VkProgramRec;
enum { VK_AO_VOLUME = 1, VK_AO_SOURCE = 2, VK_AO_COMPOSITE = 4, VK_AO_BLUR = 8, VK_AO_WIDE = 16 };
size_t vk_program_index_open(const char *dirs);
size_t vk_program_count(void);
const VkProgramRec *vk_program_record(size_t i);
unsigned vk_program_roles(VkShader *const st[6]);
void vk_program_index_close(void);
void vk_keys_shader_bytes(uint8_t out[32], const char *hex);

// vk_pipe_lib.c: portable stage combinations, optional device-specific library handles.
int vk_lib_compatible(const VkGfxKey *k);
VkPipeline vk_lib_prepare(const VkGraphicsPipelineCreateInfo *ci, int *status);
VkPipeline vk_lib_link(const VkGraphicsPipelineCreateInfo *ci);
void vk_lib_restore(int on);   // new draws take their parts from the driver's cache (before the first draw)
int vk_lib_usable(void);       // vk_lib_link may find parts
uint64_t vk_lib_count(void);
uint64_t vk_lib_links(void);
void vk_lib_destroy(void);
VkResult vk_pipe_create_cached(const VkGraphicsPipelineCreateInfo *ci, VkPipeline *out);
// 1 prepared, 0 needs compilation during a cache-only restore, -1 failed.
int vk_pipe_program(const VkProgramRec *program, VkShader *const st[6], int restore);

typedef struct { uint8_t key[32]; uint8_t stage; } VkPackKey;
// Reads the pack of each folder of the ';'-separated list (a folder without one, or with one that cannot be used,
// says why and is read loose). Returns the packs in use.
int vk_pack_open_all(const char *dirs);
void vk_pack_hold_indexed(uint64_t budget, const int *stop);
// Translation key of folder number dir (its place in the list): 1 found (*spv a copy, *iface decoded), 0 not in that
// folder's pack, -1 found with a record that cannot be read (why says why: the loose files are read).
int vk_pack_get(int dir, const uint8_t key[32], uint8_t **spv, uint64_t *spv_bytes, VkIface *iface, char *why, size_t cap);
size_t vk_pack_keys(VkPackKey **out);   // every key of each resident pack (malloc'd)
// Bytes [off, off + n) of folder dir's pack. vk_pack_order: sorted by place, the ones at most gap bytes apart joined;
// returns how many are left.
typedef struct { uint32_t dir; uint64_t off, n; } VkPackSpan;
size_t vk_pack_order(VkPackSpan *s, size_t n, uint64_t gap);
// Reads the translations of keys that an indexed pack holds once, in the file's order, so that the system has them in
// memory when each is asked for by key. Nothing is kept here. Returns the bytes read.
// doc: docs/dev/reference/vk-shaders.md#on-a-hard-disk
uint64_t vk_pack_read_ahead(const VkPackKey *keys, size_t n, const int *stop);
int vk_pack_on_hard_disk(void);   // 1: an indexed pack in use is on a drive with a seek penalty
size_t vk_pack_compute_keys(VkPackKey **out);   // all compute keys, including on-disk indices
int vk_iface_from_json(VkIface *f, const char *text, size_t n, char *why, size_t cap);   // vk_shader.c: 0 not JSON
int vk_iface_decode(const uint8_t *rec, size_t n, VkIface *out, char *why, size_t cap);   // one record; 1 whole
void vk_pack_shutdown(void);            // everything given back, a lazy pack's handle too (the end of the run)
void vk_pack_lazy_over(uint64_t bytes); // a pack of more bytes than this is read lazily, an entry at a time (self-tests)
void vk_pack_close_all(void);           // buffers given back, the indexed reader remains available

// ---- every translation loaded at the start on background threads (vk_shader_preload.c; --vk-shader-preload)
// doc: docs/dev/reference/vk-shaders.md#loaded-at-the-start
void vk_shader_preload_start(void);     // the packs read, the threads started (after the device exists)
uint64_t vk_shader_preload_budget(const PlatProcMem *mem);
int vk_shader_preload_progress(uint64_t *done, uint64_t *total, uint64_t *refused);
size_t vk_shader_preload_compute(const VkPackKey **out);
void vk_shader_preload_stop(void);      // the end: the threads joined, the packs closed, the counts logged
int vk_prewarm_thread_count(void);      // background threads for loading and making ahead: --vk-prewarm-threads, or by machine
// The translation of key and stage loaded by the preload (logged in count, not one by one); 1 loaded, 0 refused or none.
int vk_shader_preload_one(const char *key, int stage);

// ---- the pipeline key list (vk_pipe_keys.c): the graphics pipelines a run made for draws, kept beside the cache for
// the next start. doc: docs/dev/reference/vk-pipelines.md#the-key-list
enum { VK_KEYS_MAX = 32768 };      // records the list keeps
typedef struct {
    // The stages' shader keys, VS FS GS TCS TES CS (SHA-256: the same in every run); zeros: none. A graphics pipeline has
    // no CS key; a compute pipeline has only its CS key and a zero state (vk-pipelines.md#the-key-list).
    uint8_t key[6][32];
    VkGfxKey state;                // the rest of the pipeline's key, its shader ids (per run) zeroed
    uint64_t hash;                 // FNV-1a of the bytes before it
} VkKeyRec;
int vk_keys_rec_check(const VkKeyRec *r, char *why, size_t cap);   // 1: a record this build can use (no device needed)
void vk_keys_rec_make(VkKeyRec *r, const VkGfxKey *k, VkShader *const st[6]);   // st[5] ignored: a graphics pipeline
void vk_keys_rec_make_compute(VkKeyRec *r, const VkShader *cs);   // a compute pipeline's record
void vk_keys_rec_seal(VkKeyRec *r);   // its hash made from its bytes (a record built field by field)
int vk_keys_normalize(VkKeyRec *r);   // after validation, before combining records from older runs
// A key file's bytes: its whole, valid, distinct records in *out (malloc'd; *bad: those refused). 1 when the file was
// whole and current; 0 when it must be written again (why says why: another format, cut, a bad or repeated record).
int vk_keys_parse(const uint8_t *data, size_t size, VkKeyRec **out, size_t *n, uint64_t *bad, char *why, size_t cap);
uint8_t *vk_keys_bytes(const VkKeyRec *r, size_t n, size_t *size);   // a key file of these records (malloc'd)
void vk_keys_open(void);           // the start (the cache's load): reads the list
void vk_keys_note(const VkGfxKey *k, VkShader *const st[6]);   // a graphics pipeline made for a draw (any thread)
void vk_keys_note_compute(const VkShader *cs);                 // a compute pipeline made for a dispatch (any thread)
int vk_keys_flush(void);           // writes the list when it has something new (the cache saver; the end of the run)
VkKeyRec *vk_keys_list(size_t *n); // a copy of the records read at the start (malloc'd), in the order first made
// Records this PC's list does not take from now on (the shipped list's: this PC's list holds what it lacks).
void vk_keys_hold_back(const VkKeyRec *r, size_t n);
void vk_keys_close(void);

// ---- the shipped pipeline state list (vk_pipe_states.c): assets/pipeline-states/pipeline-states.txt, a sorted text
// list in the repository, merged from PCs' key lists by tools/gfx/pipe_states.py. doc: docs/dev/reference/vk-pipelines.md#the-shipped-list
// A list's text (NUL-ended): its valid, distinct records in *out (malloc'd), in the order of the text, formats as the
// table has them (not mapped to a device). 1 when every line was read; 0 when the header is wrong (no record) or a
// line was refused (*bad counts them; why says the first, with its line number).
int vk_states_parse(const char *text, VkKeyRec **out, size_t *n, uint64_t *bad, char *why, size_t cap);
// The line of a record (no newline), as tools/gfx/pipe_states.py writes it; the length, 0 when cap is too small.
size_t vk_states_line(const VkKeyRec *r, char *out, size_t cap);
int vk_states_for_device(VkKeyRec *r);   // the depth formats this device uses for the table's (vk_format_device): 1 changed
// The list's file: --vk-pipeline-states, or (that option at its default and its file missing) pipeline-states.txt beside
// the executable. 1 when that file exists.
int vk_states_path(char *out, size_t cap);
// The start (--vk-prewarm-shipped 1): the list read, checked and mapped to this device (malloc'd; NULL: none, said why).
VkKeyRec *vk_states_load(size_t *n);

// ---- pipelines made ahead of their draws from the key list (vk_pipe_prewarm.c; the made table in vk_pipe.c).
// doc: docs/dev/reference/vk-pipelines.md#made-ahead
void vk_prewarm_start(void);       // the start, after the list was read: its threads begin
void vk_prewarm_stop(void);        // the end: they stop after the one they are making; the counts logged
uint64_t vk_prewarm_made(void);    // pipelines made ahead so far
// Made ahead, skipped for a shader that cannot be loaded, for this device, failed; 1 when every thread is done.
int vk_prewarm_counts(uint64_t *made, uint64_t *skip_shader, uint64_t *skip_device, uint64_t *failed);
// The records taken at the start: this PC's list's, the shipped list's it lacked, and the shipped list's it held.
void vk_prewarm_listed(size_t *own, size_t *shipped, size_t *both);
// The pipeline of translation key tk (shader[]: VkShader.tid) made ahead by a prewarm thread into the made table:
// 1 made (*ns its time), 0 made or being made already, -1 failed (its draw makes it).
int vk_pipe_make_ahead(const VkGfxKey *tk, VkShader *const st[6], uint64_t *ns);
// The compute pipeline of translation cs made ahead by a prewarm thread, the same way (a dispatch of any game shader with
// that translation finds it): 1 made (*ns its time), 0 made or being made already, -1 failed (its dispatch makes it).
int vk_pipe_make_compute_ahead(VkShader *cs, uint64_t *ns);
// Draws that waited for a pipeline being made ahead, the time and the longest wait; draws that took one made ahead.
void vk_pipe_ahead_stats(uint64_t *waits, uint64_t *wait_ns, uint64_t *wait_max, uint64_t *used);

// ---- the replay of a submission (vk_exec*.c)
typedef struct VkJob VkJob;
// Records job's commands into cb (replay thread). CPU work after completion goes to the job (vk_job_post).
void vk_exec_record(VkJob *job, VkCommandBuffer cb);
void vk_exec_recent_log(void);   // the last programs the job being recorded drew with (--vk-serial)
void vk_exec_set_device_modes(int depth_minus_one, int lower_left);
void vk_exec_barrier(VkCommandBuffer cb);   // every write before it seen by every access after it
void vk_exec_stats_log(void);
// The draw counters since the start (the performance monitor's, gfx_perf.h; any thread).
void vk_exec_counts(uint64_t *draws, uint64_t *dispatches, uint64_t *passes, uint64_t *skipped, uint64_t *compute_skipped);
void vk_exec_destroy(void);

// ---- the GPU's time per job and per frame (vk_gputime.c)
VkQueryPool vk_gputime_pool(void);                            // two timestamps; VK_NULL_HANDLE: not measured
void vk_gputime_mark(VkCommandBuffer cb, VkQueryPool qp, int end);   // at a job's start (0) and end (1)
void vk_gputime_done(const VkQueryPool *qp, int parts, const VkJob *job);      // completion thread: the job finished
float vk_gputime_frame(uint64_t frame);
uint64_t vk_tex_upload_total(void);                           // bytes uploaded to textures so far
void vk_tex_counts(uint64_t *images, uint64_t *bytes);         // the images held now and their memory (any thread)
void vk_sync_counters(uint64_t *record_ns, uint64_t *guest_wait_ns);                       // that frame's GPU work in ms; -1 unknown
void vk_gputime_log(void);
void vk_gputime_destroy(VkQueryPool qp);                    // NULL: the trace's pool
void vk_gputime_trace_mark(VkCommandBuffer cb, const char *label);   // --vk-trace: a timestamp before this work

// ---- jobs and threads (vk_sync.c)
enum { VKJ_SUBMIT = 1, VKJ_PRESENT, VKJ_CALL };
enum { VKP_TIMESTAMP = 1, VKP_U32, VKP_ADD32, VKP_COPYBACK, VKP_RESULT };   // the last two: gpu is a host pointer, value the staging
typedef struct VkPost { uint64_t gpu; uint32_t kind, size; uint64_t value; } VkPost;   // CPU work after completion
struct Slot;
struct VkJob {
    uint64_t trace_job;            // calls without timeline signals have their own trace IDs
    FrameLink link;                // frozen at enqueue, including every command-buffer part
    int kind;
    uint64_t seq;                  // the timeline value it signals
    const uint8_t *ops;            // VKJ_SUBMIT: the resolved stream: ours to free, or lent by ops_owner
    struct NvnRec *ops_owner;      // gfx_stream_keep's, let go at completion (frame-pipeline.md#the-copies-of-a-recording)
    uint64_t bytes;
    uint32_t count;
    GfxPresent present;            // VKJ_PRESENT
    struct VkFrameSlot *picture;   // reserved by replay until completion, null for an unusable view
    VkPost *post;                  // what the completion thread writes once the GPU is done (in order)
    uint32_t npost, post_cap;
    unsigned hold;                 // VK_HOLD_*: why the game must wait for the GPU, not only for the recording
    int posted;                    // its posts are written (vk_sync.c release_ahead)
    struct VkPassLog *passes;      // vk-pass-stats (vk_pass_stats.c)
    VkJob *next;
    struct Slot *slot;             // the command buffer, descriptor pools and arena the recording uses
    VkArena *arena;                // staging: uploads and copies (host memory)
    VkArena *banks;                // what draws read: banks, converted indices (device-local host-visible first)
    uint32_t dp_used;
    void (*fn)(void *);            // VKJ_CALL
    void *fn_ctx;
    int fn_done;
    int fn_posted;                 // VKJ_CALL from vk_sync_post: nobody waits, the replay thread frees the job
    uint64_t t_queued, t_recorded;
    uint64_t step;                 // VKJ_SUBMIT: the game's step it was submitted in (0: not known, a capture's)
    int no_picture;                // VKJ_SUBMIT: that step shows no picture (frame-pipeline.md#light-replay)
};
void vk_smaa_settings(void);
int vk_scene_smaa(void);
int vk_scene_gtao(void);
void vk_quality_clear(VkImage depth);
void vk_quality_frame_end(void);   // after a frame's picture: its next use reads the settings again
int vk_smaa_level(void);   // off, low, medium, high (0..3)
void vk_smaa_record(VkCommandBuffer cb, VkJob *job, VkImage frame, VkImageView *view, VkFormat format, uint32_t w, uint32_t h);
int vk_smaa_active(void);  // preset on the last composed picture, zero when bypassed
void vk_smaa_stop(void);
void vk_job_post(VkJob *j, uint32_t kind, uint64_t gpu, uint32_t size, uint64_t value);
VkDescriptorSet vk_job_descriptor_set(VkJob *j, VkDescriptorSetLayout layout);
int vk_sync_start(void);
void vk_sync_enqueue(VkJob *j);    // guest thread, in submission order; the job is freed once completed
uint64_t vk_sync_fence(void);
uint64_t vk_sync_completed(void);
VkCommandBuffer vk_sync_submit_prefix(VkJob *j);   // at a pass boundary, returns a new buffer or NULL
uint64_t vk_sync_prefixes(void);   // early submissions in the last run
int vk_sync_wait(uint64_t value, uint64_t timeout_ns);
// The same for the game's own fences: the last job whose game memory is free again, at most a frame ahead of the GPU.
uint64_t vk_sync_released(void);
int vk_sync_wait_released(uint64_t value, uint64_t timeout_ns);
void vk_sync_drain(void);          // everything enqueued is done
void vk_sync_thread_mark(const char *name);   // the calling thread is one of the back end's own (at its start)
const char *vk_sync_own_thread(void);         // the calling thread's name if it is one of the back end's, else NULL
void vk_sync_stop(void);
// Runs fn(ctx) on the replay thread after the jobs queued before it were submitted; returns when it is done.
void vk_sync_on_replay(void (*fn)(void *), void *ctx);
// The same without waiting: fn(ctx) runs on the replay thread once every job queued before this call was submitted,
// before any job queued after it is recorded. fn owns ctx.
void vk_sync_post(void (*fn)(void *), void *ctx);
uint64_t vk_sync_submitted(void);   // the last job submitted (in a posted function: the last one queued before it)
VkQueryPool vk_gputime_pool_of(uint32_t n);        // n timestamps; null where the queue has none
double vk_gputime_ms(uint64_t from, uint64_t to);   // between two of them
VkCommandBuffer vk_sync_one_shot_begin(void);   // replay thread (or inside vk_sync_on_replay) only
void vk_sync_one_shot_end(VkCommandBuffer cb);  // submits and waits
extern PlatMutex g_qlock;          // the VkQueue
extern uint64_t g_vk_frames;       // presents recorded so far

// ---- present (vk_present.c)
typedef struct {
    int window;                    // open a window (else off-screen)
    int present_mode;              // VkPmWant (vk_backend.h)
    const char *shots;             // "120,300,600": frames to save as PNG
    const char *shot_dir;
    const char *shot_prefix;
    int fullscreen;                // the window starts full screen (borderless, on its monitor)
} VkPresentOptions;
int vk_present_init(const VkPresentOptions *o);
int vk_shot_selected(const char *shots, uint64_t frame);
// Replay thread: records the copy of the presented texture into a frame image of the back end (job j's commands).
void vk_present_record(const GfxPresent *p, VkJob *j, VkCommandBuffer cb);
// The 95th percentile of the last 64 paced frames' time from the game's present call to their GPU work done (ns);
// 0 until 16 are known. GfxBackend.present_cost. doc: docs/dev/reference/vk-present.md#the-frame
uint64_t vk_present_cost(void);
void vk_present_ready(struct VkFrameSlot *picture, uint64_t ready_ns);   // completion thread, after publication
void vk_present_stop(void);
void vk_present_stats_log(void);
int vk_present_window_open(void);   // 0 once the user closed the window
// Positive frame and swapchain extents. Only exact format matches can use a raw copy.
typedef struct { VkRect2D rect; int bars, copy, scale; } VkPictureTransfer;
VkPictureTransfer vk_present_transfer(VkExtent2D src, VkExtent2D dst, VkFormat from, VkFormat to);
// The last picture shown: its size and the size it was scaled to in the window; 0 before the first (any thread).
void vk_present_sizes(uint32_t *in_w, uint32_t *in_h, uint32_t *out_w, uint32_t *out_h);
// The host display's refresh rate under the window when the swapchain was last made (0: not told) and whether it
// presents with FIFO (V-Sync); 0, 0 before the first (any thread).
void vk_present_pace(GfxPerfCounters *c);
// What the present-mode and full-screen appliers asked of the present thread (the self-tests): the VkPmWant now, the
// full screen the window should be in (-1: as opened), whether the swapchain is still to be made again.
void vk_present_wanted(int *present_mode, int *fullscreen, int *remake);

// ---- the window's size (vk_window_size.c). doc: docs/dev/reference/window.md#the-size
#define VK_WINDOW_MIN_W 640
#define VK_WINDOW_MIN_H 360
#define VK_WINDOW_MAX_W 7680
#define VK_WINDOW_MAX_H 4320
// A window-size value read: auto (*w = *h = 0) or "WxH" in range; 0 for anything else.
int vk_window_size_parse(const char *v, int *w, int *h);
// The drawable area the setting asks for: its size, or the picture's (pic_w x pic_h) for auto or a bad value; made
// smaller, its shape kept, to fit area_w x area_h (0: not known). Returns 1 for a size the player chose (kept in
// pixels across a monitor's scale), 0 for Automatic.
int vk_window_size_want(const char *setting, int pic_w, int pic_h, int area_w, int area_h, int *w, int *h);
void vk_window_size_hooks(void);   // its check and its list (window-size-now) registered (vk_present_settings)
// The window-size applier's request and the drag's write (the self-tests): the size wanted ("auto" or "WxH"), whether
// the present thread still has to apply it.
void vk_present_window_wanted(char *size, size_t cap, int *pending);
// A size the player dragged the window to, saved as the setting through the menu's interface (the present thread,
// at the end of a drag; the self-tests). 1 when the setting changed.
int vk_present_window_dragged(int width, int height);

// ---- the monitor and the full-screen mode (vk_display_choice.c). doc: docs/dev/reference/window.md#the-monitor
// A fullscreen-mode value read: borderless (*out all 0) or "WxH@Hz" in range; 0 for anything else.
int vk_display_mode_parse(const char *v, PlatMode *out);
// The mode of that size in a monitor's list with the nearest rate; 0 when it lists none of that size.
int vk_display_mode_pick(const PlatMode *have, int n, PlatMode want, PlatMode *out);
// The monitor a display value names, by name (any case) or by its number from 1; -1: none, or auto.
int vk_display_pick(const PlatMonitor *have, int n, const char *want);
// The modes the menu offers of a monitor's list: 16:9 or the desktop's own size, 720 lines or more; largest first.
int vk_display_modes_shown(const PlatMode *have, int n, int desk_w, int desk_h, PlatMode *out, int cap);
int vk_display_chosen(const char *want, PlatMonitor *out);   // the monitor a value names on this PC now; 0: none
void vk_display_on(const char *id);   // the monitor the window is on (the present thread): whose modes are listed
void vk_display_hooks(void);          // the checks, lists and capabilities registered (vk_present_settings)
void vk_display_start(void);          // the run's values read (vk_present_init)
// What the two settings ask of the present thread; move: whether the window is still to be moved (asking takes the
// request, NULL leaves it).
void vk_display_wanted(char *display, size_t cap, PlatMode *mode, int *move);

// ---- the present mode (vk_present_mode.c). doc: docs/dev/reference/vk-present.md#present-mode
// The mode for want (VkPmWant) from the n modes the surface offers, and why, for the log: a mode asked for that the
// surface lacks falls back to auto's choice for the resolved display.
VkPresentModeKHR vk_present_mode_pick(int want, PlatVrr vrr, const VkPresentModeKHR *offered, uint32_t n, const char **why);
int vk_present_display_changed(const PlatDisplay *a, const PlatDisplay *b);
// The log's line for a monitor event; tools/gfx/frame_stats.py reads it. doc: docs/dev/reference/vk-present.md#frame-statistics
void vk_present_display_event_text(const PlatDisplayEvent *e, char *out, size_t cap);
PlatVrr vk_vrr_parse(const char *value);
PlatVrr vk_vrr_resolve(PlatVrr declaration, PlatVrr detected);
typedef enum { VK_WAIT_CONSOLE, VK_WAIT_PROVIDER, VK_WAIT_READY } VkPictureWait;
VkPictureWait vk_present_wait(PlatVrr vrr, VkPresentModeKHR mode, int paced, int timed, int replay);
VkPresentModeKHR vk_present_mode_asked(int want);       // the one mode want names; VK_PRESENT_MODE_MAX_ENUM_KHR: auto
const char *vk_present_mode_name(VkPresentModeKHR m);   // "FIFO", "MAILBOX"...
const char *vk_present_want_name(int want);              // "auto", "fifo"...

// ---- single-colour host draws (vk_screen.c)
VkShaderModule vk_screen_shader(const uint32_t *words, size_t bytes);
VkPipeline vk_screen_pipeline(VkFormat fmt, VkPipelineLayout layout, VkShaderModule vs, VkShaderModule fs,
                              const VkPipelineVertexInputStateCreateInfo *input, VkBool32 blend);

// ---- the overlay (vk_overlay.c), on the present thread (vk_overlay() itself is in vk_backend.h)
// The newest list handed to the overlay taken (one atomic load when none came); 1 when it shows something.
int vk_overlay_visible(void);
// Draws the shown list over img (fmt, w x h pixels, now in `layout`) in cb; returns the layout img is left in (the
// same when nothing was drawn). The present thread waits for cb before the next picture.
VkImageLayout vk_overlay_record(VkCommandBuffer cb, VkImage img, VkFormat fmt, uint32_t w, uint32_t h,
                                VkImageLayout layout);
void vk_overlay_target_size(uint32_t w, uint32_t h);   // the swapchain's size (0 x 0: none)
void vk_overlay_forget_targets(void);                   // before the swapchain's images go away
void vk_overlay_destroy(void);
void vk_overlay_stats_log(void);

extern VkConfig g_vkcfg;   // vk_backend.c: the options as the back end was made with
// The setters vk_live.c's appliers call (the Advanced tab's settings applied at once): on 0 or 1 sets the value its
// module reads at each use; -1 only reads it. Each returns the value in force.
int vk_mem_trim_set(int on);
int vk_indirect_set(int on);
int vk_viewport_fix_set(int on);
void vk_sync_serial_set(int on);   // vk-serial: each job waited for at once (vk_sync.c)
void vk_present_close(void);        // as if the window's close button was pressed (also with no window)

// The present thread saw the window close: on_close runs on a thread of its own, which can end the run in full.
void vk_backend_window_closed(void);
const char *vk_pipe_cache_path(void);   // the pipeline cache's file (after vk_pipe_cache_load)

// A message logged once per `what` (vk_exec.c; any part of the back end may use it).
void vk_exec_once(const char *what, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// ---- vk_trace.c: --vk-trace=N (replay thread)
void vk_trace_set(uint64_t frame);
int vk_trace_active(void);                         // the job being recorded belongs to the traced frame
int vk_trace_full(void);                           // texture dumps, pixel history and GPU timestamps for --vk-trace
uint64_t vk_trace_frame(void);                     // the number of the frame being recorded (presents so far)
void vk_trace_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void vk_trace_note(uint32_t view, const char *role);   // a texture view the traced frame used
void vk_trace_present(const GfxPresent *p);        // after each present job: saves the traced frame's textures
