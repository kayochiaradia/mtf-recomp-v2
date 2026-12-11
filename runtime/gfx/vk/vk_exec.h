// The replay's own state, shared by vk_exec.c (the stream, draws, render passes), vk_exec_bind.c (banks and
// descriptors) and vk_exec_xfer.c (copies, clears, reports). Replay thread only. doc: docs/dev/reference/vk-backend.md#replay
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
    VkJob *job;
    VkCommandBuffer cb;
    int observe_views;             // setting sampled once per replay job
    const VkTexView *view_sample;   // first resolved sampled view of this draw (copy provider only)
    int rendering;                 // a dynamic render pass is open
    int targets_dirty;             // the render targets changed since it was opened
    uint32_t width, height;        // the open pass's area
    uint32_t layers;               // the open pass's layers (a layered target: a clear covers them all)
    const VkTexView *color[8], *depth;
    uint64_t draws, skipped, dispatches;
    VkRecordedDepth recorded_depth;
    int have_depth_state;
    VkPipeline bound_graphics;
    uint32_t viewport_count, scissor_count;
    VkViewport recorded_viewports[16];
    VkRect2D recorded_scissors[16];
    VkViewport vp[16];             // the draw's viewports as the device takes them (vk_viewport.c)
    uint32_t nvp;
    float vp_k[16][4];             // per viewport: the clip-space correction (identity inside the limits): the fan-out
                                   // program's binding, viewport 0's the constant a vp_fix pipeline is pushed
} VkRec;

void vk_view_record_draw(const VkRec *r, const VkGfxKey *key, const VkPipe *pipe);

extern VkNvnState g_st;
extern int g_depth_minus_one, g_lower_left;

void vk_trace_pixel(VkRec *r, uint64_t draw, const VkShader *vs, const VkShader *fs);   // vk_trace.c: after a traced draw (--vk-trace-pixel)
void vk_exec_end_pass(VkRec *r);   // closes the open render pass and orders what it wrote before what follows
int vk_exec_begin_pass(VkRec *r);  // opens a pass on the current render targets (0: none usable)

// vk_exec_bind.c: the descriptor set of a draw or dispatch (textures prepared first, outside the pass). 0: skipped.
int vk_exec_bind(VkRec *r, VkPipe *p, VkPipelineBindPoint bp, const uint32_t groups[3], uint32_t base_instance);

// vk_exec_xfer.c
void vk_exec_xfer(VkRec *r, const NvnOp *op);   // copies, clears, fills, updates, reports, events

// vk_viewport.c: a viewport past the device's limits (docs/dev/reference/vk-caps.md#viewport-limits). Heights keep
// their sign (the upper-left flip is in them).
typedef struct { float max_w, max_h, lo, hi; } VkVpLimits;   // maxViewportDimensions, viewportBoundsRange
int vk_viewport_fits(const VkViewport *v, const VkVpLimits *l);   // 1: inside the limits as it is
int vk_viewport_clamp(VkViewport *v, const VkVpLimits *l);   // kept inside the limits (the projection changes); 1: was not
// On an axis past the limits the viewport becomes the target's extent and k the clip-space correction that keeps the
// game's window positions (x' = x k0 + w k2, y' = y k1 + w k3); k is the identity and 0 returned when it fits.
int vk_viewport_correct(VkViewport *v, float k[4], const VkVpLimits *l, float target_w, float target_h);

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
