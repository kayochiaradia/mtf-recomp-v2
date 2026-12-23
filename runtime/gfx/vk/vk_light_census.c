// The light replay's census (MTF_DIAG_LIGHT_LOG, a diagnostic; vk_light.c applies the rule): a row a step of its
// commands, what was left out and kept, the targets drawn most; the log names once each compute program dispatched,
// each texture copied into a buffer, each program and texture for which a dispatch was left out and each texture a
// draw that ran read whose last write was left out. Replay thread only.
// doc: docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture
#include "vk_light_census.h"

#include <stdio.h>
#include <string.h>

#include "base/log.h"
#include "nvn/nvn_ids.h"

enum { CENSUS_TARGETS = 32 };

typedef struct {
    const VkTex *t;
    uint32_t w, h, run, draws, left;
    int format;
} CensusTarget;

typedef struct {
    uint64_t step;
    int no_picture;
    uint32_t jobs, draws, left, kept_occasional, kept_storage, mixed, clears, clears_left, dispatches, dispatches_left;
    uint32_t uploads, copies, copies_frozen, reports, stale_reads;
    CensusTarget tgt[CENSUS_TARGETS];
    uint32_t ntgt, more;
} Census;

int vk_light_census;
static FILE *g_log;
static Census g_c;
static uint64_t g_copies_frozen, g_stale_reads;   // the run's, steps without a picture (copies) and all (reads)
static int g_seen_left, g_seen_read, g_seen_once;   // entries of the once-a-run lists (note_left, ...)

int light_census_open(const char *path) {
    if (!(g_log = fopen(path, "w"))) {
        rt_say("vk light: cannot write the census %s; the run goes on without it", path);
        return 0;
    }
    setvbuf(g_log, NULL, _IOFBF, 1 << 16);
    vk_light_census = 1;
    fputs("step\tno_picture\tjobs\tdraws\tleft_out\tkept_occasional\tkept_storage\tmixed\tclears\tclears_left\t"
          "dispatches\tdispatches_left\tuploads\tcopies\tcopies_frozen\treports\tstale_reads\ttargets\n", g_log);
    rt_log("vk light (diagnostic): census of the steps' commands in %s", path);
    return 1;
}

static void flush(void) {
    const Census *c = &g_c;
    if (!g_log || !c->step) return;
    fprintf(g_log, "%llu\t%d\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t",
            (unsigned long long)c->step, c->no_picture, c->jobs, c->draws, c->left, c->kept_occasional, c->kept_storage,
            c->mixed, c->clears, c->clears_left, c->dispatches, c->dispatches_left, c->uploads, c->copies,
            c->copies_frozen, c->reports, c->stale_reads);
    // the targets in the order of their first draw: width x height : format : steps in a row before : draws, and
    // after a slash those left out
    for (uint32_t i = 0; i < c->ntgt; i++) {
        fprintf(g_log, "%s%ux%u:%d:r%u:%u", i ? " " : "", c->tgt[i].w, c->tgt[i].h, c->tgt[i].format, c->tgt[i].run,
                c->tgt[i].draws);
        if (c->tgt[i].left) fprintf(g_log, "/%u", c->tgt[i].left);
    }
    if (c->more) fprintf(g_log, " +%u", c->more);
    fputc('\n', g_log);
}

void light_census_job(uint64_t step, int no_picture) {
    if (step != g_c.step) {
        flush();
        memset(&g_c, 0, sizeof g_c);
        g_c.step = step;
    }
    g_c.no_picture |= no_picture, g_c.jobs++;
}

int light_census_draw(const VkTexView *v, const LightTarget *t, uint64_t step) {
    Census *c = &g_c;
    c->draws++;
    if (!v) return -1;   // a draw counts for its first target (the shadow casters: the depth alone)
    for (uint32_t i = 0; i < c->ntgt; i++)
        if (c->tgt[i].t == v->tex) {
            c->tgt[i].draws++;
            return (int)i;
        }
    if (c->ntgt == CENSUS_TARGETS) {
        c->more++;
        return -1;
    }
    c->tgt[c->ntgt] = (CensusTarget){v->tex, v->width, v->height, light_run_before(t, step), 1, 0, (int)v->format};
    return (int)c->ntgt++;
}

void light_census_kept(int storage, int mixed) {
    if (storage) g_c.kept_storage++;
    else g_c.kept_occasional++;
    g_c.mixed += mixed != 0;
}

void light_census_left(int target) {
    g_c.left++;
    if (target >= 0) g_c.tgt[target].left++;
}

void light_census_clear_left(void) { g_c.clears_left++; }

// Named once each program and texture for which a dispatch was left out (why the rule left it out).
static void note_left(const VkRec *r, uint64_t step) {
    static struct { uint64_t program; const VkTex *t; } seen[48];
    int nseen = g_seen_left;
    const VkTexView *v = r->light_why;
    const VkTex *t = v ? v->tex : NULL;
    for (int i = 0; i < nseen; i++)
        if (seen[i].program == g_st.program && seen[i].t == t) return;
    if (nseen == 48) return;
    seen[nseen].program = g_st.program, seen[nseen].t = t, g_seen_left = nseen + 1;
    if (!v) {
        rt_log("vk light (census): step %llu: a dispatch of program %llu left out: more storage images than counted",
               (unsigned long long)step, (unsigned long long)g_st.program);
        return;
    }
    const LightTarget *l = vk_tex_light(v->tex);
    rt_log("vk light (census): step %llu: a dispatch of program %llu left out: it binds a %ux%u texture (format %d) %s "
           "(last drawn in step %llu, the last of %u in a row; last write left out in step %llu, last run in %llu)",
           (unsigned long long)step, (unsigned long long)g_st.program, v->width, v->height, (int)v->format,
           light_steady(l, step) ? "drawn every step" : "whose last write was left out", (unsigned long long)l->drawn,
           l->run, (unsigned long long)l->left, (unsigned long long)l->wrote);
}

void light_census_dispatch_left(const VkRec *r, uint64_t step) {
    g_c.dispatches_left++;
    note_left(r, step);
}

// doc: docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture
void vk_light_read(const VkRec *r, const VkTexView *v) {
    static const VkTex *seen[32];
    int nseen = g_seen_read;
    uint64_t step = r->job->step;
    if (!v || !v->tex || !step) return;
    const LightTarget *t = vk_tex_light(v->tex);
    if (!t->left || t->left < t->wrote) return;   // its last write ran: what the whole replay gives
    g_stale_reads++, g_c.stale_reads++;
    for (int i = 0; i < nseen; i++)
        if (seen[i] == v->tex) return;
    if (nseen == 32) return;
    seen[nseen] = v->tex, g_seen_read = nseen + 1;
    rt_log("vk light (census): step %llu (%s) reads a %ux%u texture (format %d) whose last write, in step %llu, was "
           "left out (the game last drew into it in step %llu, the last of %u in a row)", (unsigned long long)step,
           r->light ? "no picture" : "a picture", v->width, v->height, (int)v->format, (unsigned long long)t->left,
           (unsigned long long)t->drawn, t->run);
}

// Named once each compute program dispatched and each texture copied into a buffer (what a step holds that is not a
// draw: what a step without a picture keeps).
static void note_once(const VkRec *r, const NvnOp *op, const uint64_t *w) {
    static uint64_t seen[64];
    int nseen = g_seen_once;
    uint64_t key = 0;
    char what[256] = "";
    if (op->proc == NVN_ID_nvnCommandBufferDispatchCompute) {
        uint32_t mask;
        uint64_t sh[8];
        if (!vk_program_get(g_st.program, &mask, sh) || !sh[5]) return;
        const VkShader *cs = vk_shader_get(sh[5]);
        if (!cs || (!cs->bind && cs->nbind)) return;
        key = g_st.program;
        int n = snprintf(what, sizeof what, "dispatch %ux%ux%u, program %llu:", (unsigned)w[0], (unsigned)w[1],
                         (unsigned)w[2], (unsigned long long)g_st.program);
        for (int b = 0; b < cs->nbind && n < (int)sizeof what - 40; b++)
            if (cs->bind[b].kind == VKB_STORAGE || cs->bind[b].kind == VKB_IMAGE || cs->bind[b].kind == VKB_TEXTURE)
                n += snprintf(what + n, sizeof what - (size_t)n, " %s%s",
                              cs->bind[b].kind == VKB_STORAGE ? "buffer" : cs->bind[b].type,
                              cs->bind[b].kind == VKB_TEXTURE ? "" : cs->bind[b].written ? "(written)" : "(read)");
    } else {
        const VkTexView *src = op->words > 1 ? vk_tex_view((uint32_t)w[0], NULL, "light replay") : NULL;
        if (!src) return;
        key = (uint64_t)src->width << 40 | (uint64_t)src->height << 20 | (uint64_t)src->format | 1ull << 63;
        snprintf(what, sizeof what, "copy of a %ux%u texture (format %d, drawn in the %u steps before) into a buffer",
                 src->width, src->height, (int)src->format, light_run_before(vk_tex_light(src->tex), r->job->step));
    }
    for (int i = 0; i < nseen; i++)
        if (seen[i] == key) return;
    if (nseen == 64) return;
    seen[nseen] = key, g_seen_once = nseen + 1;
    rt_log("vk light (census): step %llu: %s", (unsigned long long)r->job->step, what);
}

void vk_light_op(const VkRec *r, const NvnOp *op, const uint64_t *w) {
    Census *c = &g_c;
    switch (op->proc) {
    case NVN_ID_nvnCommandBufferDispatchCompute: c->dispatches++, note_once(r, op, w); break;
    case NVN_ID_nvnCommandBufferClearTexture:
    case NVN_ID_nvnCommandBufferClearTexturei:
    case NVN_ID_nvnCommandBufferClearTextureui:
    case NVN_ID_nvnCommandBufferClearDepthStencil:
    case NVN_ID_nvnCommandBufferClearColor:
    case NVN_ID_nvnCommandBufferClearColori:
    case NVN_ID_nvnCommandBufferClearColorui: c->clears++; break;
    case NVN_ID_nvnCommandBufferCopyBufferToTexture: c->uploads++; break;
    case NVN_ID_nvnCommandBufferCopyTextureToBuffer:
    case NVN_ID_nvnCommandBufferCopyTextureToTexture: {
        // a copy out of a texture the replay left as it was copies the last picture's content (a known limit)
        const VkTexView *src = op->words > 1 ? vk_tex_view((uint32_t)w[0], NULL, "light replay") : NULL;
        if (r->light && src && src->tex && light_frozen(vk_tex_light(src->tex), r->job->step))
            c->copies_frozen++, g_copies_frozen++;
        c->copies++;
        if (op->proc == NVN_ID_nvnCommandBufferCopyTextureToBuffer) note_once(r, op, w);
        break;
    }
    case NVN_ID_nvnCommandBufferReportCounter:
    case NVN_ID_nvnCommandBufferReportValue: c->reports++; break;
    default: break;
    }
}

void light_census_finish(void) {
    flush();
    if (g_log) fclose(g_log), g_log = NULL;
    vk_light_census = 0;
    if (g_copies_frozen)
        rt_log("vk light (census): %llu copies in steps without a picture read a texture the replay left as it was",
               (unsigned long long)g_copies_frozen);
    if (g_stale_reads)
        rt_log("vk light (census): %llu reads by draws that ran of a texture whose last write was left out",
               (unsigned long long)g_stale_reads);
    memset(&g_c, 0, sizeof g_c);
    g_copies_frozen = g_stale_reads = 0;
    g_seen_left = g_seen_read = g_seen_once = 0;   // the once-a-run notes start over with the run
}
