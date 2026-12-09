// The replay's own state, shared by vk_exec.c (the stream, draws, render passes), vk_exec_bind.c (banks and
// descriptors) and vk_exec_xfer.c (copies, clears, reports). Replay thread only. doc: docs/dev/reference/vk-backend.md#replay
#pragma once
#include "vk_int.h"

typedef struct { uint64_t addr, size; } VkRange;

enum { VP_SWIZZLE_IDENTITY = 0 | 2 << 3 | 4 << 6 | 6 << 9 };   // +x +y +z +w

// What NVN's command buffer state holds: it persists from one submission to the next, as the console's GPU state.
typedef struct {
    VkRange ubo[6][18], ssbo[6][16], vb[16];
    uint32_t tex[6][32], img[6][8], sep_tex[6][128], sep_smp[6][32];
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

// The graphics state a command buffer holds, by the calls that set it (vk_exec.c, --vk-dyn-diff:
// docs/dev/reference/vk-backend.md#state-sent-when-changed). set: a bit per DS_* call made; vb_set: a bit per vertex
// binding bound (16: the default attribute's). Only the fields of the calls made are meaningful.
enum {
    DS_VP, DS_SC, DS_CULL, DS_FRONT, DS_TOPO, DS_DEPTH_TEST, DS_DEPTH_WRITE, DS_DEPTH_OP, DS_BOUNDS_TEST,
    DS_STENCIL_TEST, DS_DISCARD, DS_BIAS_ON, DS_RESTART,                   // one value each (VkCbState.one)
    DS_STENCIL_OP = DS_RESTART + 1,                                        // front, back
    DS_STENCIL_REF = DS_STENCIL_OP + 2, DS_STENCIL_WRITE = DS_STENCIL_REF + 2,
    DS_STENCIL_COMPARE = DS_STENCIL_WRITE + 2,                             // front, back each
    DS_BOUNDS = DS_STENCIL_COMPARE + 2, DS_BIAS, DS_BLEND, DS_LINE_WIDTH, DS_PIPE, DS_COUNT
};
typedef struct {
    uint32_t set, vb_set;
    struct { uint32_t n; VkViewport v[16]; } vp;
    struct { uint32_t n; VkRect2D r[16]; } sc;
    uint32_t one[DS_RESTART - DS_CULL + 1];
    uint32_t stencil_op[2][4];         // per face: fail, pass, depth fail, compare
    uint32_t stencil[3][2];            // reference, write mask, compare mask; per face
    float bounds[2], bias[3], blend[4], line_width;   // bias as vkCmdSetDepthBias takes it: constant, clamp, slope
    VkPipeline pipe;
    VkBuffer vb[17];
    VkDeviceSize voff[17], vsize[17], vstride[17];
} VkCbState;

typedef struct {
    VkJob *job;
    VkCommandBuffer cb;
    int rendering;                 // a dynamic render pass is open
    int targets_dirty;             // the render targets changed since it was opened
    uint32_t width, height;        // the open pass's area
    uint32_t layers;               // the open pass's layers (a layered target: a clear covers them all)
    const VkTexView *color[8], *depth;
    uint64_t draws, skipped, dispatches;
    VkViewport vp[16];             // the draw's viewports as the device takes them (vk_viewport.c)
    uint32_t nvp;
    float vp_k[16][4];             // per viewport: the clip-space correction of the program that fans out (identity)
    VkCbState held;                // what the command buffer holds as --vk-dyn-diff 1 sends it (zero: nothing yet)
} VkRec;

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
