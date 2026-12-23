// The replay's diagnostics of draws: --vk-trace's lines for a draw and for one with no pipeline, --vk-serial's last
// programs of a job (named when the GPU fails it), --vk-skip's shaders not drawn. Replay thread only.
// doc: docs/dev/reference/vk-backend.md#replay
#include <stdio.h>
#include <string.h>

#include "nvn/nvn.h"
#include "vk_exec.h"

// The current job's last programs (--vk-serial names them when the GPU fails the job): stage keys, ring of 24.
static struct { const char *k[2]; uint64_t program; VkGfxKey key; uint32_t n; } g_recent[24];
static uint32_t g_nrecent;

void vk_exec_recent_reset(void) { g_nrecent = 0; }

void vk_exec_note_recent(uint64_t program, const char *a, const char *b, const VkGfxKey *key) {
    uint32_t last = (g_nrecent + 23) % 24;
    if (g_nrecent && g_recent[last].program == program && g_recent[last].k[0] == a && g_recent[last].k[1] == b &&
        (!key || !memcmp(&g_recent[last].key, key, sizeof *key))) {
        g_recent[last].n++;
        return;
    }
    uint32_t at = g_nrecent % 24;
    g_recent[at].program = program, g_recent[at].k[0] = a, g_recent[at].k[1] = b, g_recent[at].n = 1;
    if (key) g_recent[at].key = *key;
    else memset(&g_recent[at].key, 0, sizeof g_recent[at].key);
    g_nrecent++;
}

void vk_exec_recent_log(void) {
    uint32_t n = g_nrecent < 24 ? g_nrecent : 24;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t at = (g_nrecent - n + i) % 24;
        const VkGfxKey *k = &g_recent[at].key;
        rt_log("vk:   program %#llx: %.16s %.16s x%u: samples %u a2c %u mask %#x colour %u/%u/%u depth %u stencil %u "
               "blend %#x channels %#x topology %u gs %u tess %u",
               (unsigned long long)g_recent[at].program, g_recent[at].k[0] ? g_recent[at].k[0] : "-",
               g_recent[at].k[1] ? g_recent[at].k[1] : "-", g_recent[at].n, k->samples, k->a2c, k->sample_mask,
               k->color_fmt[0], k->color_fmt[1], k->color_fmt[2], k->depth_fmt, k->stencil_fmt, k->blend_enable,
               k->channel_mask, k->topology_class, k->shader[2] != 0, k->shader[3] != 0);
    }
}

// --vk-skip: a shader whose key starts with one of the option's prefixes (debugging a lost GPU).
int vk_exec_skipped_shader(const VkPipe *p) {
    const char *list = g_vkcfg.skip;
    if (!list || !*list) return 0;
    for (int s = 0; s < 5; s++) {
        if (!p->stage[s]) continue;
        for (const char *a = list; *a;) {
            size_t n = strcspn(a, ",");
            if (n && !strncmp(p->stage[s]->key, a, n)) {
                vk_exec_once(p->stage[s]->key, "vk exec: --vk-skip: draws with shader %.16s are not drawn", p->stage[s]->key);
                return 1;
            }
            a += n + (a[n] == ',');
        }
    }
    return 0;
}

// --vk-trace: why a draw has no pipeline, by stage (a shader not usable says why).
void vk_exec_trace_no_pipeline(const VkPipe *p) {
    if (!vk_trace_active()) return;
    uint32_t mask;
    uint64_t sh[8];
    char line[640];
    int n = snprintf(line, sizeof line, "draw of program %#llx: no pipeline%s: skipped", (unsigned long long)g_st.program,
                     p && p->pipe ? " (a --vk-skip shader)" : "");
    if (vk_program_get(g_st.program, &mask, sh))
        for (int i = 0; i < 5 && n > 0 && n < (int)sizeof line; i++) {
            if (!(mask >> i & 1)) continue;
            const VkShader *s = vk_shader_get(sh[i]);
            n += snprintf(line + n, sizeof line - (size_t)n, "; stage %d %.12s %s", i, s ? s->key : "?",
                          !s ? "not loaded" : s->module ? "ok" : s->missing ? s->missing : "not usable");
        }
    vk_trace_log("%s", line);
}

// The vertex attributes the vertex program reads (location format @stream+offset, stride, divisor), then the first
// two vertices of its buffers as the game wrote them (raw words, before the format's decoding).
static void trace_vertices(const VkShader *vs) {
    char line[1024];
    int n = 0;
    for (int loc = 0; loc < 16 && n < (int)sizeof line - 96; loc++) {
        if (!(vs->inputs_mask >> loc & 1)) continue;
        const uint8_t *a = (const uint8_t *)&g_st.vattr[loc];
        uint32_t st = vk_state_field(VKS_VATTR_STREAM, a);
        const uint8_t *v = (const uint8_t *)&g_st.vstream[st];
        n += snprintf(line + n, sizeof line - (size_t)n, " %d:%s@%u+%u/%u%s", loc,
                      vk_format_name((int)vk_state_field(VKS_VATTR_FORMAT, a)), st, vk_state_field(VKS_VATTR_OFFSET, a),
                      vk_state_field(VKS_VSTREAM_STRIDE, v), vk_state_field(VKS_VSTREAM_DIVISOR, v) ? " per instance" : "");
    }
    vk_trace_log("  vertex attributes:%s", n ? line : " none");
    n = 0;
    for (int loc = 0; loc < 16 && n < (int)sizeof line - 120; loc++) {
        if (!(vs->inputs_mask >> loc & 1)) continue;
        const uint8_t *a = (const uint8_t *)&g_st.vattr[loc];
        uint32_t st = vk_state_field(VKS_VATTR_STREAM, a), off = vk_state_field(VKS_VATTR_OFFSET, a);
        uint32_t stride = vk_state_field(VKS_VSTREAM_STRIDE, (const uint8_t *)&g_st.vstream[st]);
        uint64_t avail = 0;
        const uint8_t *m = g_st.vb[st].addr ? gfx_gpu_to_host(g_st.vb[st].addr + off, &avail) : NULL;
        n += snprintf(line + n, sizeof line - (size_t)n, " %d:", loc);
        for (uint32_t v = 0; v < 2 && m; v++)
            for (uint32_t i = 0; i < 3 && (uint64_t)v * stride + i * 4 + 4 <= avail; i++) {
                uint32_t word;
                memcpy(&word, m + v * stride + i * 4, 4);
                n += snprintf(line + n, sizeof line - (size_t)n, "%s%08x", i ? "." : v ? "|" : "", word);
            }
    }
    vk_trace_log("  first vertices:%s", n ? line : " none");
}

// --vk-trace: a draw recorded (number: the run's draws before it).
void vk_exec_trace_draw(const VkRec *r, const Draw *d, const VkPipe *p, VkPrimitiveTopology topo, uint64_t number) {
    const VkViewport *v = &g_st.vp[0];
    const VkViewport *device = &r->recorded_viewports[0];
    const VkRect2D *sc = &r->recorded_scissors[0];
    char extra[64] = "";   // the geometry and tessellation stages, when the program has them
    for (int i = 2, n = 0; i < 5; i++)
        if (p->stage[i]) n += snprintf(extra + n, sizeof extra - (size_t)n, " %s %.12s", i == 2 ? "gs" : i == 3 ? "tcs" : "tes",
                                       p->stage[i]->key);
    vk_trace_log("draw %u: mode %d topology %d, %u vertices x %u, first %u, base vertex %d; program %#llx vs %.12s fs %.12s%s; "
                 "targets %u %u %u %u depth %u (%ux%u); viewport %g,%g %gx%g depth %g..%g; blend %#x mask %#x; "
                 "a2c %u, depth test %u write %u func %u, stencil %u, cull %u; "
                 "device viewport0 %g,%g %gx%g; scissor0 %d,%d %ux%u%s",
                 (unsigned)number, d->mode, (int)topo, d->count, d->instances, d->first, d->base_vertex,
                 (unsigned long long)g_st.program, p->stage[0] ? p->stage[0]->key : "-", p->stage[1] ? p->stage[1]->key : "-",
                 extra,
                 g_st.nrt > 0 ? g_st.rt[0] : 0, g_st.nrt > 1 ? g_st.rt[1] : 0, g_st.nrt > 2 ? g_st.rt[2] : 0,
                 g_st.nrt > 3 ? g_st.rt[3] : 0, g_st.zt, r->width, r->height, v->x, v->y, v->width, v->height,
                 g_st.depth[0][0], g_st.depth[0][1], vk_state_field(VKS_COLOR_BLEND_MASK, (const uint8_t *)&g_st.color),
                 g_st.channel_mask, vk_state_field(VKS_MS_A2C, g_st.ms), vk_state_field(VKS_DS_DEPTH_TEST, g_st.ds),
                 vk_state_field(VKS_DS_DEPTH_WRITE, g_st.ds), vk_state_field(VKS_DS_DEPTH_FUNC, g_st.ds),
                 vk_state_field(VKS_DS_STENCIL_TEST, g_st.ds), vk_state_field(VKS_POLY_CULL, (const uint8_t *)&g_st.poly),
                 device->x, device->y, device->width, device->height, sc->offset.x, sc->offset.y,
                 sc->extent.width, sc->extent.height, p->stage[1] && p->stage[1]->game_composite ? "; scene composite" : "");
    if (p->stage[2] && g_st.nvp > 1) {   // a geometry stage may send a primitive to the other viewports
        char vps[640];
        int m = 0;
        for (int i = 1; i < g_st.nvp && m < (int)sizeof vps - 64; i++)
            m += snprintf(vps + m, sizeof vps - (size_t)m, " %d:%g,%g %gx%g", i, g_st.vp[i].x, g_st.vp[i].y,
                          g_st.vp[i].width, g_st.vp[i].height);
        vk_trace_log("  viewports%s", vps);
    }
    if (p->stage[0]) trace_vertices(p->stage[0]);
}
