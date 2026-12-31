// The replay's own state, shared by vk_exec.c (the stream, state commands, render passes, dispatches), vk_exec_draw.c
// (draws), vk_exec_state.c (dynamic state and vertex/index bindings as recorded), vk_exec_bind.c (banks and
// descriptors), vk_exec_xfer.c (copies, clears, reports) and vk_exec_trace.c (diagnostics of draws). Replay thread
// only. doc: docs/dev/reference/vk-backend.md#replay
#pragma once
#include "vk_int.h"

typedef struct { uint64_t addr, size; } VkRange;

enum { VP_SWIZZLE_IDENTITY = 0 | 2 << 3 | 4 << 6 | 6 << 9 };   // +x +y +z +w

// Bank 2 stores each 32-bit handle in the low word of an eight-byte slot. Keep this as the binding
// state itself so a texture bind updates one slot and every draw reads the bank directly.
typedef union {
    struct {
        uint8_t header[0x20];
        uint64_t tex[32], img[8], reserved, sep_tex[128], sep_smp[32];
    };
    uint8_t bytes[0x1000];
} VkTextureBank;
_Static_assert(offsetof(VkTextureBank, img) == 0x120 && offsetof(VkTextureBank, sep_tex) == 0x168 &&
               offsetof(VkTextureBank, sep_smp) == 0x568, "NVN graphics texture bank layout");

// What NVN's command buffer state holds: it persists from one submission to the next, as the console's GPU state.
typedef struct {
    VkRange ubo[6][18], ssbo[6][16], vb[16];
    VkTextureBank texture_bank[6];
    uint32_t vattr[16];
    uint64_t vstream[16];
    uint64_t program;
    uint8_t blend[8][8], ds[8], ms[24];
    uint32_t color, channel_mask, poly;
    uint32_t rt[8], zt;            // render targets: interned texture views (0 none)
    int nrt;
    VkViewport vp[16];
    uint16_t vp_swizzle[16];       // per viewport: 4 x 3 bits, NVN_VIEWPORT_SWIZZLE_* of x, y, z, w
    VkRect2D sc[16];
    float depth[16][2];            // per viewport: near, far (SetDepthRange sets all, SetDepthRanges some)
    int nvp, nsc;
    float blend_color[4], line_width, point_size, alpha_ref;
    float bias[3];                 // factor, units, clamp
    uint32_t stencil_ref[2], stencil_mask[2], stencil_vmask[2], sample_mask, restart_index;
    int depth_bounds, depth_clamp, discard, restart, patch_size, render_enable;
    float bounds[2];
    uint64_t tex_pool, tex_count, smp_pool, smp_count;
    uint64_t copy_row, copy_img;
} VkNvnState;

// Values already emitted into this command buffer. All game graphics pipelines use dynamic depth and stencil.
typedef struct {
    uint8_t ds[8];
    uint32_t ref[2], mask[2], vmask[2];
    float bounds[2];
    int bounds_test;
} VkRecordedDepth;

typedef struct {
    uint32_t poly;
    VkPrimitiveTopology topology;
    int discard, restart;
    float bias[3], blend_color[4], line_width;
} VkRecordedRaster;

typedef struct {
    VkBuffer buffer[17];
    VkDeviceSize offset[17], size[17], stride[17];
    uint64_t requests, calls;
} VkRecordedVertices;

// What a draw does not work out again. doc: docs/dev/reference/vk-backend.md#kept-between-draws
// The handlers of the state commands count the changes of g_st that each kept answer reads, so an equal count means
// equal state. The counts only grow, over every start of the back end; code that writes g_st itself must count too.
typedef struct { uint64_t key, view, raster; } VkChanges;
extern VkChanges g_changes;
enum { KEEP_OFF, KEEP_ON, KEEP_CHECK };   // CHECK: worked out all the same and compared
enum { KEEP_PIPELINE, KEEP_VIEWPORTS, KEEP_RASTER, KEEP_TEXTURES, KEEP_N };
typedef struct { int mode; uint64_t asked, kept, wrong; } VkKeep;
extern VkKeep g_keep[KEEP_N];
// Whether a kept answer (found: there is one) is used; counted. In check mode it never is.
static inline int vk_exec_keep(int what, int found) {
    VkKeep *k = &g_keep[what];
    k->asked++, k->kept += found != 0;
    return found && k->mode == KEEP_ON;
}
void vk_exec_keep_wrong(int what);   // check mode: the kept answer was not the new one (the new one is drawn)

typedef struct {
    VkJob *job;
    VkCommandBuffer cb;
    uint64_t serial;               // of this recording, never used twice (0: none: nothing is kept from it)
    int light;                     // a step without a picture: replayed light (vk_light.c)
    int light_stale;               // such a step: the dispatch's bindings read a texture it leaves as it was
    int light_nout;                // the dispatch's storage images, written (vk_light.c)
    VkTex *light_out[8];
    const VkTexView *light_why;    // the census: the binding that made the dispatch's bindings stale
    int observe_views;             // setting sampled once per replay job
    const VkTexView *view_sample;   // first resolved sampled view of this draw (copy provider only)
    VkImage post_input;
    int scene_effects;
    int rendering;                 // a dynamic render pass is open
    uint32_t settled;              // the game's barriers, transfers and target changes so far (vk_feedback.c)
    int targets_dirty;             // the render targets changed since it was opened
    int skip;                      // --vk-barrier-skip in this job (0 while a frame is traced)
    int ordered;                   // nothing was recorded since the last full barrier
    uint32_t width, height;        // the open pass's area
    uint32_t layers;               // the open pass's layers (a layered target: a clear covers them all)
    const VkTexView *color[8], *depth;
    uint64_t draws, skipped, dispatches;
    VkRecordedDepth recorded_depth;
    int have_depth_state;
    VkRecordedRaster recorded_raster;
    int have_raster_state;
    uint64_t raster_change;        // g_changes.raster when depth, stencil and raster were last recorded for a draw
    VkPipeline bound_graphics;
    VkRecordedVertices vertices;
    VkBuffer index_buffer;
    VkDeviceSize index_offset;
    VkIndexType index_type;
    uint64_t index_requests, index_repeated;
    VkDescriptorBufferInfo driver_bank[8]; // bank 0, five stage-specific texture banks, viewport correction
    uint64_t bank_requests, bank_hits, bank_bytes_saved;
    VkPipelineLayout descriptor_layout; // layout of the last graphics descriptors written in this command buffer
    VkDescriptorSet graphics_set;   // last ordinary graphics set, also on a descriptor cache hit
    uint64_t court_next;            // only that next draw in this pass may reuse the painted mesh
    uint64_t graphics_writes, saved_writes, reused_sets;
    struct {
        const VkBinding *binding;
        VkDescriptorBufferInfo buffer;
    } inline_bank[6];              // immutable shader constants uploaded in this job, by stage
    uint32_t viewport_count, scissor_count;
    VkViewport recorded_viewports[16];
    VkRect2D recorded_scissors[16];
    VkViewport vp[16];             // the draw's viewports as the device takes them (vk_viewport.c)
    uint32_t nvp;
    int have_viewports;            // vp_k is what viewports() worked out last (vk_exec_draw.c)
    float vp_k[16][4];             // per viewport: the clip-space correction (identity inside the limits): the fan-out
                                   // program's binding, viewport 0's the constant a vp_fix pipeline is pushed
} VkRec;

// Whether a command records work after the last full barrier. doc: docs/dev/reference/vk-backend.md#barriers
typedef enum {
    OP_OTHER,      // draws, and every command not listed as one of the others: taken as recording some
    OP_STATE,      // records nothing
    OP_ORDERS,     // Barrier and DispatchCompute: their handlers decide
    OP_TRANSFER,   // copies and clears: those outside a pass end with a full barrier of their own
} VkOpOrder;
VkOpOrder vk_exec_op_order(uint32_t proc);

// Full barriers since the back end started: written, left out as repeats.
typedef struct { uint64_t written, repeated; } VkBarrierCounts;
void vk_exec_barrier_counts(VkBarrierCounts *out);

void vk_view_record_draw(const VkRec *r, const VkGfxKey *key, const VkPipe *pipe);
void vk_exec_bind_index(VkRec *r, VkBuffer buffer, VkDeviceSize offset, VkIndexType type);

extern VkNvnState g_st;
VkRect2D vk_exec_scissor(const VkRec *r, VkRect2D rect);
void vk_quality_draw(VkRec *r, int composite);
int vk_quality_gtao(void);      // the frame's choice (vk_smaa.c), read at its first use
int vk_quality_effects(void);   // GTAO or SMAA before the interface in this frame
VkPipe *vk_quality_pass(VkRec *r, VkPipe *p, const VkGfxKey *key);
extern int g_depth_minus_one, g_lower_left;

void vk_trace_pixel(VkRec *r, uint64_t draw, const VkShader *vs, const VkShader *fs);   // vk_trace.c: after a traced draw (--vk-trace-pixel)
void vk_exec_end_pass(VkRec *r);   // closes the open render pass and orders what it wrote before what follows
int vk_exec_open_pass(VkRec *r);   // resolve targets and start rendering (0 if none usable)

// A draw checks twice because preparing textures can close the pass during binding. Keep the common
// case outside the stack frame for the attachment descriptions. doc: docs/dev/reference/vk-backend.md#replay
static inline int vk_exec_begin_pass(VkRec *r) {
    return (r->rendering && !r->targets_dirty) || vk_exec_open_pass(r);
}

// vk_exec_bind.c: the descriptor set of a draw or dispatch (textures prepared first, outside the pass). 0: skipped.
int vk_exec_bind(VkRec *r, VkPipe *p, VkPipelineBindPoint bp, const uint32_t groups[3], uint32_t base_instance);

// vk_exec_state.c: what a draw emits only when the command buffer does not have it yet
void vk_exec_state_init(void);      // the default vertex attribute's buffer (the back end's first job)
void vk_exec_state_destroy(void);
void vk_exec_dynamic_state(VkRec *r, VkPrimitiveTopology topo);   // scissors, viewports (r->vp), depth, raster
void vk_exec_raster(VkRec *r, VkRecordedRaster raster);
void vk_exec_bind_vertices(VkRec *r, uint32_t used);          // the streams the draw's vertex program reads
uint32_t vk_exec_restore_slots(VkRecordedVertices *to, const VkRecordedVertices *from, uint32_t slots);
void vk_exec_vertex_slots(VkRec *r, uint32_t changed);

// vk_exec.c
typedef void (*VkExecHandler)(VkRec *r, const NvnOp *op, const uint64_t *w);   // a command's handler
uint64_t vk_exec_passes(void);      // render passes opened so far

// vk_exec_xfer.c
void vk_exec_invalidate_graphics(VkRec *r);
int vk_blit_r11(VkRec *r, const VkTexView *src, const VkTexView *dst, const VkImageBlit *b, VkFilter filter);
VkShaderModule vk_blit_triangle(void);
void vk_blit_destroy(void);
// vk_stencil_clear.c: the bits of `mask` in the bound stencil target's rectangle. 0: not done (nothing recorded).
int vk_stencil_clear(VkRec *r, VkRect2D rect, uint32_t value, uint32_t mask);
void vk_stencil_clear_destroy(void);
// vk_feedback.c: whether a sampled view is the colour target's own pixels; the view to sample instead, of a copy made
// now, the pass closed (VK_NULL_HANDLE: no copy could be made).
int vk_feedback_same(const VkTexView *sampled, const VkTexView *target);
VkImageView vk_feedback_view(VkRec *r, const VkTexView *v, const VkTexView *target);
void vk_feedback_destroy(void);
void vk_exec_xfer(VkRec *r, const NvnOp *op);   // copies, clears, fills, updates, reports, events

// vk_viewport.c: a viewport past the device's limits (docs/dev/reference/vk-caps.md#viewport-limits). Heights keep
// their sign (the upper-left flip is in them).
typedef struct { float max_w, max_h, lo, hi; } VkVpLimits;   // maxViewportDimensions, viewportBoundsRange
int vk_viewport_fits(const VkViewport *v, const VkVpLimits *l);   // 1: inside the limits as it is
int vk_viewport_clamp(VkViewport *v, const VkVpLimits *l);   // kept inside the limits (the projection changes); 1: was not
// On an axis past the limits the viewport becomes the target's extent and k the clip-space correction that keeps the
// game's window positions (x' = x k0 + w k2, y' = y k1 + w k3); k is the identity and 0 returned when it fits.
int vk_viewport_correct(VkViewport *v, float k[4], const VkVpLimits *l, float target_w, float target_h);
void vk_viewport_jitter(VkViewport *v, const float offset[2], const float bounds[2]);

// A draw. Direct: count .. index_addr. Indirect (ind != 0): the GPU reads up to `max` records of `stride` bytes (0:
// tightly packed) at GPU address ind, and the number of them to draw from count_addr when it is not 0.
typedef struct {
    int mode, indexed, type;
    uint32_t count, first, instances, base_instance;
    int32_t base_vertex;
    uint64_t index_addr;
    uint64_t ind, count_addr;
    uint32_t max, stride;
} Draw;

// vk_exec_indirect.c: indirect draws (docs/dev/reference/vk-backend.md#indirect-draws)
enum { VK_IND_ONE = 1, VK_IND_LOOP, VK_IND_COUNT };   // one command for all records, one per record, a GPU count
typedef struct {
    uint32_t one, stride, records;   // bytes of a record; bytes from one record to the next; records at most
    uint64_t bytes;                  // the arguments' range: stride * (records - 1) + one
    int form;                        // VK_IND_*; 0 with records 0 (nothing to draw)
    const char *refused;             // why the draw cannot be made in Vulkan here (NULL: it can)
} VkIndPlan;
// What a draw needs from the device, decided without a GPU (the self-test's subject).
void vk_indirect_plan(const Draw *d, const VkCaps *c, VkIndPlan *out);
int vk_indirect_check(const Draw *d, VkIndPlan *pl);   // logs a refusal once and counts it; 0: not drawn
int vk_indirect_record(VkRec *r, const Draw *d, const VkIndPlan *pl);   // indices bound, commands recorded; 0: none
void vk_indirect_stats_log(void);

// vk_exec_draw.c: the draw commands. Counts: replay thread writes, any thread reads (relaxed).
typedef struct { uint64_t draws, skipped, disabled, patch_draws, tess_draws; } VkExecDrawCounts;
void vk_exec_draw_counts(VkExecDrawCounts *out);
void vk_exec_draw_handlers(VkExecHandler *table);   // the draw commands' entries of the table by procedure id
void vk_exec_viewport_log(void);   // the end of the run: draws whose viewport was past the device's limits

// vk_exec_trace.c: --vk-trace, --vk-serial, --vk-skip
void vk_exec_recent_reset(void);   // a job's start
void vk_exec_note_recent(uint64_t program, const char *a, const char *b, const VkGfxKey *key);
int vk_exec_skipped_shader(const VkPipe *p);   // 1: a --vk-skip shader (logged once)
void vk_exec_trace_no_pipeline(const VkPipe *p);
void vk_exec_trace_draw(const VkRec *r, const Draw *d, const VkPipe *p, VkPrimitiveTopology topo, uint64_t number);
