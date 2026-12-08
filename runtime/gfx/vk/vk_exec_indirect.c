// Indirect draws: DrawArraysIndirect, DrawElementsIndirect and MultiDraw{Arrays,Elements}IndirectCount. The GPU reads
// the arguments, and the number of draws, from the game's memory, where the game or an earlier dispatch of the same
// submission wrote them: the stadium's tessellated grass is drawn only with DrawElementsIndirect, one quad patch as
// many instances as the record says (the game wrote 4 indices, 447 instances; about 500 to 1,150 such draws on the
// tournament route; what they add to the picture: docs/dev/game/rendering.md).
// doc: docs/dev/reference/vk-backend.md#indirect-draws
//
// Ported from the old project's op_draw_idx_ind and op_draw_ind_multi (MarioTennisFeverRecomp
// runtime/vk_exec_draw.c @ cf470a7, MIT; THIRD_PARTY_NOTICES.md), reorganised: what a draw needs from the device is a
// plan decided without a GPU (vk_indirect_plan, the self-test's subject), recording is apart. The ranges are bound as
// vk_pool.c's rules say for a range that is only read: the mirror, or the import where the GPU wrote (vk_pool_wrote,
// so a dispatch's arguments are read where it wrote them); in copy mode the pool's device copy. NVN's records
// NVNdrawArraysIndirectData {count, instances, first, base instance} and NVNdrawElementsIndirectData {count,
// instances, first index, base vertex, base instance} are VkDrawIndirectCommand and VkDrawIndexedIndirectCommand
// word for word. The vertex program reads the base instance as gl_BaseInstance (sm86/glsl/builder.py), so the
// arguments' own value reaches it; c[0][0x644] of the other stages is 0, as in the old project.
#include <stdio.h>
#include <string.h>

#include "base/cfg.h"
#include "nvn/nvn.h"
#include "vk_exec.h"

static uint64_t g_cmds, g_records, g_counted, g_loops, g_refused;   // commands, records at most, with a GPU count,
                                                                    // drawn one record at a time, not drawn

void vk_indirect_plan(const Draw *d, const VkCaps *c, VkIndPlan *out) {
    memset(out, 0, sizeof *out);
    out->one = d->indexed ? (uint32_t)sizeof(VkDrawIndexedIndirectCommand) : (uint32_t)sizeof(VkDrawIndirectCommand);
    out->stride = d->stride ? d->stride : out->one;
    out->records = d->max;
    if (!out->records) return;
    if (d->mode == NVN_DRAW_PRIMITIVE_QUADS) {   // the CPU rebuilds quads' indices; here it does not know the count
        out->refused = "quads (their indices are rebuilt on the CPU, which does not know an indirect count)";
        return;
    }
    if (d->indexed && d->type == NVN_INDEX_TYPE_UNSIGNED_BYTE && !c->index_u8) {
        out->refused = "8-bit indices without index-uint8 (the CPU widens them, which needs the count)";
        return;
    }
    if (out->records > 1 && (out->stride % 4 || out->stride < out->one)) {   // VUID-vkCmdDrawIndirect-drawCount-00476
        out->refused = "a stride that is not a multiple of 4 or shorter than a record";
        return;
    }
    if (d->count_addr && !c->draw_indirect_count) {
        out->refused = "a GPU draw count without draw-indirect-count (vk-caps.md)";
        return;
    }
    uint32_t limit = c->limits.maxDrawIndirectCount ? c->limits.maxDrawIndirectCount : 1;
    if (d->count_addr) {
        out->form = VK_IND_COUNT;
        if (out->records > limit) out->records = limit;   // the GPU's count is clamped to maxDrawCount anyway
    } else {
        out->form = out->records > 1 && (!c->multi_draw_indirect || out->records > limit) ? VK_IND_LOOP : VK_IND_ONE;
    }
    out->bytes = (uint64_t)out->stride * (out->records - 1) + out->one;
}

static int g_on = -1;   // --vk-indirect-draws 0: not drawn, as before 2026-12-08; set at once by vk_live.c's applier
int vk_indirect_set(int on) {
    if (on < 0) on = __atomic_load_n(&g_on, __ATOMIC_RELAXED);
    if (on < 0) on = (int)cfg_int("vk-indirect-draws");
    int was = __atomic_exchange_n(&g_on, on, __ATOMIC_RELAXED);
    if (was >= 0 && was != on)
        rt_log("vk exec: indirect draws %s (vk-indirect-draws); so far %llu indirect draws, %llu not drawn",
               on ? "drawn" : "left out", (unsigned long long)g_cmds, (unsigned long long)g_refused);
    return on;
}

int vk_indirect_check(const Draw *d, VkIndPlan *pl) {
    int on = vk_indirect_set(-1);
    vk_indirect_plan(d, &g_vk.caps, pl);
    const char *why = !on ? "--vk-indirect-draws 0" : pl->refused;
    if (!why && pl->records) return 1;
    if (why) {
        g_refused++;
        char what[24];
        snprintf(what, sizeof what, "indirect %.14s", why);
        vk_exec_once(what, "vk exec: indirect draws not drawn: %s", why);
    }
    return 0;
}

static int bind_indices(VkRec *r, const Draw *d) {
    static const uint32_t SIZE[3] = {1, 2, 4};
    uint32_t isz = SIZE[d->type >= 0 && d->type < 3 ? d->type : 2];
    VkSpan sp;
    if (!vk_pool_read(d->index_addr, 0, &sp) || sp.off % isz) {   // the count is the GPU's: the pool to its end
        vk_exec_once("indirect index", "vk exec: an indirect draw's index buffer at %#llx is in no memory pool or not "
                     "aligned to its index size: skipped", (unsigned long long)d->index_addr);
        return 0;
    }
    vkCmdBindIndexBuffer(r->cb, sp.buf, sp.off, isz == 1 ? VK_INDEX_TYPE_UINT8_EXT : isz == 2 ? VK_INDEX_TYPE_UINT16
                                                                                         : VK_INDEX_TYPE_UINT32);
    return 1;
}

// The span of n bytes at GPU address a, 4-byte aligned in its buffer (VUID-vkCmdDrawIndirect-offset-02710).
static int args_span(uint64_t a, uint64_t n, VkSpan *sp, const char *what) {
    if (vk_pool_read(a, n, sp) && sp->avail >= n && !(sp->off % 4)) return 1;
    vk_exec_once(what, "vk exec: indirect draw %s at %#llx (%llu bytes) in no memory pool, past its end or not 4-byte "
                 "aligned: skipped", what, (unsigned long long)a, (unsigned long long)n);
    return 0;
}

static void trace(const Draw *d, const VkIndPlan *pl) {
    if (!vk_trace_active()) return;
    uint64_t avail = 0;
    const uint8_t *m = gfx_gpu_to_host(d->ind, &avail);
    uint32_t v[5] = {0};
    if (m && avail >= pl->one) memcpy(v, m, pl->one);
    vk_trace_log("  indirect: up to %u record(s) of %u bytes, stride %u, at %#llx, count at %#llx (0: none); the first "
                 "as the CPU sees it now (the GPU may write it before the draw): %u %u %u %u %u", pl->records, pl->one,
                 pl->stride, (unsigned long long)d->ind, (unsigned long long)d->count_addr, v[0], v[1], v[2], v[3], v[4]);
}

int vk_indirect_record(VkRec *r, const Draw *d, const VkIndPlan *pl) {
    VkSpan a, c = {0};
    if (!args_span(d->ind, pl->bytes, &a, "arguments")) return 0;
    if (pl->form == VK_IND_COUNT && !args_span(d->count_addr, 4, &c, "count")) return 0;
    if (d->indexed && !bind_indices(r, d)) return 0;
    if (pl->form == VK_IND_COUNT) {
        if (d->indexed) vkCmdDrawIndexedIndirectCount(r->cb, a.buf, a.off, c.buf, c.off, pl->records, pl->stride);
        else vkCmdDrawIndirectCount(r->cb, a.buf, a.off, c.buf, c.off, pl->records, pl->stride);
        g_counted++;
    } else {
        uint32_t n = pl->form == VK_IND_LOOP ? pl->records : 1, per = pl->form == VK_IND_LOOP ? 1 : pl->records;
        for (uint32_t i = 0; i < n; i++) {   // without multiDrawIndirect: one command per record
            VkDeviceSize off = a.off + (VkDeviceSize)i * pl->stride;
            if (d->indexed) vkCmdDrawIndexedIndirect(r->cb, a.buf, off, per, pl->stride);
            else vkCmdDrawIndirect(r->cb, a.buf, off, per, pl->stride);
        }
        g_loops += pl->form == VK_IND_LOOP;
    }
    if (!g_cmds++)
        rt_log("vk exec: first indirect draw: %s, %u record(s), stride %u%s%s", d->indexed ? "indexed" : "not indexed",
               pl->records, pl->stride, pl->form == VK_IND_COUNT ? ", count from GPU memory" : "",
               g_vk.caps.indirect_first_instance ? "" : "; no drawIndirectFirstInstance: a record's base instance other "
                                                        "than 0 is not defined in Vulkan (vk-caps.md)");
    g_records += pl->records;
    trace(d, pl);
    return 1;
}

void vk_indirect_stats_log(void) {
    rt_log("vk exec: %llu indirect draws (%llu records at most, %llu with a count from GPU memory, %llu one record "
           "at a time), %llu not drawn (reasons logged above)", (unsigned long long)g_cmds,
           (unsigned long long)g_records, (unsigned long long)g_counted, (unsigned long long)g_loops,
           (unsigned long long)g_refused);
}
