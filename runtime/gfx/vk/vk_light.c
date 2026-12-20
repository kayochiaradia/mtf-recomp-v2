// The light replay of steps without a picture (vk_light.h): the rule of vk_light_rule.c applied to the replay.
// doc: docs/dev/reference/frame-pipeline.md#light-replay
//
// A step without a picture (draw_skip.c) still submits everything the game recorded: a step that did not submit lost
// the glyph uploads made in it (letters missing in menus, plano-31 r9 against r11). Its jobs arrive marked
// (VkJob.no_picture); the replay leaves out of them
// - every draw and clear into targets the game draws every step (light_steady), and into the window's pictures: the
//   next picture draws them again. Measured (plano-31 investigation D, qGrass, a picture every 2 steps, upscaler off):
//   a submission of such a step 0.16 ms of GPU time against 0.99 ms for the others of the same run;
// - every dispatch that binds a texture whose content is not what the whole step would give it (light_frozen): run on
//   the last picture's targets, one of them made the game draw a third of its shadow casters in the next step;
//   left out, its outputs keep the last picture's values and the game draws them all.
// It keeps the copies (glyph uploads, the 1x1 texture the game reads back), buffer clears and updates, reports and
// events, draws into targets the game does not draw every step (one-shot textures; the HUD's character portraits, drawn
// every other step), and draws whose program writes storage.
//
// Diagnostics (environment, read once; frame-pipeline.md#diagnostics-of-steps-without-a-picture):
//   MTF_DIAG_LIGHT=0          steps without a picture replay whole (a wrong picture with the rule against without)
//   MTF_DIAG_LIGHT_LOG=path   the census: a row a step of its commands, what was left out, the targets drawn most
#include "vk_light.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "nvn/nvn_ids.h"
#include "vk_light_rule.h"

enum { PROGRAM_CACHE = 512, CENSUS_TARGETS = 32, SET_MAX = 9 };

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
static int g_ready, g_off;
static Census g_c;
// The run's counts, steps without a picture only.
static uint64_t g_jobs, g_left, g_kept_occasional, g_kept_storage, g_mixed, g_clears_left, g_dispatches_left,
    g_dispatches_run, g_copies_frozen, g_stale_reads;
// The current target set (the draws of a pass share it): looked up once a job and target set.
static struct {
    uint64_t job;
    int nrt;
    uint32_t rt[8], zt;
    int n;
    const VkTexView *v[SET_MAX];
    LightTarget *t[SET_MAX];
} g_set;
static uint64_t g_job_count;
static struct { uint64_t serial; int writes; } g_programs[PROGRAM_CACHE];

static void init(void) {
    const char *v = getenv("MTF_DIAG_LIGHT");
    g_off = v && *v && atoi(v) == 0;
    if (g_off) rt_log("vk light (diagnostic): MTF_DIAG_LIGHT=0: steps without a picture replay whole");
    if ((v = getenv("MTF_DIAG_LIGHT_LOG")) && *v) {
        if ((g_log = fopen(v, "w"))) {
            setvbuf(g_log, NULL, _IOFBF, 1 << 16);
            vk_light_census = 1;
            fputs("step\tno_picture\tjobs\tdraws\tleft_out\tkept_occasional\tkept_storage\tmixed\tclears\tclears_left\t"
                  "dispatches\tdispatches_left\tuploads\tcopies\tcopies_frozen\treports\tstale_reads\ttargets\n", g_log);
            rt_log("vk light (diagnostic): census of the steps' commands in %s", v);
        } else {
            rt_say("vk light: cannot write the census %s; the run goes on without it", v);
        }
    }
    g_ready = 1;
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

void vk_light_job(VkRec *r) {
    if (!g_ready) init();
    const VkJob *j = r->job;
    r->light = !g_off && j->step && j->no_picture;
    g_set.job = ++g_job_count;   // a new job: the window may have shown a texture since (vk_present.c), look again
    g_set.n = -1;
    g_jobs += r->light;
    if (!vk_light_census) return;
    if (j->step != g_c.step) {
        flush();
        memset(&g_c, 0, sizeof g_c);
        g_c.step = j->step;
    }
    g_c.no_picture |= j->no_picture, g_c.jobs++;
}

// Whether any stage of the program writes a storage buffer or image; -1 not known yet (a shader not loaded).
static int writes_storage(uint64_t serial) {
    uint32_t h = (uint32_t)(serial * 0x9E3779B97F4A7C15ull >> 55) % PROGRAM_CACHE;
    if (g_programs[h].serial == serial && serial) return g_programs[h].writes;
    uint32_t mask;
    uint64_t sh[8];
    if (!vk_program_get(serial, &mask, sh)) return -1;
    int writes = 0;
    for (int s = 0; s < 5; s++) {
        if (!(mask & 1u << s) || !sh[s]) continue;
        const VkShader *v = vk_shader_get(sh[s]);
        if (!v || (!v->bind && v->nbind)) return -1;
        for (int b = 0; b < v->nbind; b++)
            writes |= (v->bind[b].kind == VKB_STORAGE || v->bind[b].kind == VKB_IMAGE) && v->bind[b].written;
    }
    g_programs[h].serial = serial, g_programs[h].writes = writes;
    return writes;
}

// The current render targets (colour, then depth) and their rule state; each noted as drawn in this step.
static void target_set(uint64_t step) {
    if (g_set.n >= 0 && g_set.nrt == g_st.nrt && g_set.zt == g_st.zt && !memcmp(g_set.rt, g_st.rt, sizeof g_set.rt))
        return;
    g_set.nrt = g_st.nrt, g_set.zt = g_st.zt, g_set.n = 0;
    memcpy(g_set.rt, g_st.rt, sizeof g_set.rt);
    for (int i = 0; i <= g_st.nrt && i < SET_MAX; i++) {
        uint32_t id = i < g_st.nrt ? g_st.rt[i] : g_st.zt;
        const VkTexView *v = id ? vk_tex_view(id, NULL, "light replay") : NULL;
        if (!v || !v->tex) continue;
        LightTarget *t = vk_tex_light(v->tex);
        light_drawn(t, step);
        g_set.v[g_set.n] = v, g_set.t[g_set.n++] = t;
    }
}

static CensusTarget *census_draw(uint64_t step) {
    Census *c = &g_c;
    c->draws++;
    if (!g_set.n) return NULL;
    const VkTexView *v = g_set.v[0];   // a draw counts for its first target (the shadow casters: the depth alone)
    for (uint32_t i = 0; i < c->ntgt; i++)
        if (c->tgt[i].t == v->tex) {
            c->tgt[i].draws++;
            return &c->tgt[i];
        }
    if (c->ntgt == CENSUS_TARGETS) {
        c->more++;
        return NULL;
    }
    c->tgt[c->ntgt] = (CensusTarget){v->tex, v->width, v->height, light_run_before(g_set.t[0], step), 1, 0,
                                     (int)v->format};
    return &c->tgt[c->ntgt++];
}

// doc: docs/dev/reference/frame-pipeline.md#light-replay
int vk_light_draw(VkRec *r) {
    uint64_t step = r->job->step;
    if (!step) return 0;   // a capture's job: steps are not known
    target_set(step);
    CensusTarget *ct = vk_light_census ? census_draw(step) : NULL;
    if (!r->light) {
        for (int i = 0; i < g_set.n; i++) light_wrote(g_set.t[i], step);
        return 0;
    }
    int storage = writes_storage(g_st.program), mixed;
    if (!light_leave_draw((const LightTarget *const *)g_set.t, g_set.n, step, storage, &mixed)) {
        for (int i = 0; i < g_set.n; i++) light_wrote(g_set.t[i], step);
        if (storage) g_kept_storage++, g_c.kept_storage += vk_light_census;
        else g_kept_occasional++, g_c.kept_occasional += vk_light_census;
        g_mixed += mixed, g_c.mixed += mixed && vk_light_census;
        return 0;
    }
    for (int i = 0; i < g_set.n; i++) light_left(g_set.t[i], step);
    g_left++, g_c.left += vk_light_census;
    if (ct) ct->left++;
    return 1;
}

// doc: docs/dev/reference/frame-pipeline.md#light-replay
int vk_light_clear(VkRec *r, const VkTexView *v) {
    uint64_t step = r->job->step;
    if (!step || !v || !v->tex) return 0;
    LightTarget *t = vk_tex_light(v->tex);
    if (r->light && light_leave_clear(t, step)) {
        light_left(t, step);
        g_clears_left++, g_c.clears_left += vk_light_census;
        return 1;
    }
    light_wrote(t, step);
    return 0;
}

// doc: docs/dev/reference/frame-pipeline.md#light-replay
void vk_light_bound(VkRec *r, const VkTexView *v, int written) {
    uint64_t step = r->job->step;
    VkTex *t = v ? v->tex : NULL;
    if (!t || !step) return;
    if (r->light && light_frozen(vk_tex_light(t), step)) {
        if (!r->light_stale) r->light_why = v;
        r->light_stale = 1;
    }
    if (!written) return;
    for (int i = 0; i < r->light_nout; i++)
        if (r->light_out[i] == t) return;   // bound again (the scene's own bind repeats the dispatch's)
    // More outputs than the list holds: in doubt, the dispatch does not run (its outputs could not all be marked).
    if (r->light_nout == (int)(sizeof r->light_out / sizeof r->light_out[0])) r->light_stale |= r->light;
    else r->light_out[r->light_nout++] = t;
}

// The census names once each program and texture for which a dispatch was left out (why the rule left it out).
static void note_left(const VkRec *r, uint64_t step) {
    static struct { uint64_t program; const VkTex *t; } seen[48];
    static int nseen;
    const VkTexView *v = r->light_why;
    const VkTex *t = v ? v->tex : NULL;
    for (int i = 0; i < nseen; i++)
        if (seen[i].program == g_st.program && seen[i].t == t) return;
    if (nseen == 48) return;
    seen[nseen].program = g_st.program, seen[nseen++].t = t;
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

// doc: docs/dev/reference/frame-pipeline.md#light-replay
int vk_light_dispatch(VkRec *r) {
    uint64_t step = r->job->step;
    if (!step) return 0;   // a capture's job: steps are not known
    int leave = r->light && r->light_stale;
    // what the dispatch writes holds this step's values when it runs, the last picture's when it is left out: a later
    // dispatch of the step that reads them is left out too (light_frozen)
    for (int i = 0; i < r->light_nout; i++)
        if (leave) light_left(vk_tex_light(r->light_out[i]), step);
        else light_wrote(vk_tex_light(r->light_out[i]), step);
    if (!r->light) return 0;
    if (!leave) {
        g_dispatches_run++;
        return 0;
    }
    g_dispatches_left++, g_c.dispatches_left += vk_light_census;
    if (vk_light_census) note_left(r, step);
    return 1;
}

// doc: docs/dev/reference/frame-pipeline.md#diagnostics-of-steps-without-a-picture
void vk_light_read(const VkRec *r, const VkTexView *v) {
    static const VkTex *seen[32];
    static int nseen;
    uint64_t step = r->job->step;
    if (!v || !v->tex || !step) return;
    const LightTarget *t = vk_tex_light(v->tex);
    if (!t->left || t->left < t->wrote) return;   // its last write ran: what the whole replay gives
    g_stale_reads++, g_c.stale_reads++;
    for (int i = 0; i < nseen; i++)
        if (seen[i] == v->tex) return;
    if (nseen == 32) return;
    seen[nseen++] = v->tex;
    rt_log("vk light (census): step %llu (%s) reads a %ux%u texture (format %d) whose last write, in step %llu, was "
           "left out (the game last drew into it in step %llu, the last of %u in a row)", (unsigned long long)step,
           r->light ? "no picture" : "a picture", v->width, v->height, (int)v->format, (unsigned long long)t->left,
           (unsigned long long)t->drawn, t->run);
}

// The census names once each compute program dispatched and each texture copied into a buffer (what a step holds that
// is not a draw: what a step without a picture keeps).
static void note_once(const VkRec *r, const NvnOp *op, const uint64_t *w) {
    static uint64_t seen[64];
    static int nseen;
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
    seen[nseen++] = key;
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

void vk_light_finish(void) {
    if (!g_ready) return;
    flush();
    if (g_log) fclose(g_log), g_log = NULL;
    vk_light_census = 0;
    if (g_jobs)
        rt_log("vk light: %llu jobs of steps without a picture: %llu draws left out, %llu run (%llu into targets not "
               "drawn every step, %llu of them also into one drawn every step; %llu for programs that write storage); "
               "%llu clears left out; %llu dispatches left out, %llu run", (unsigned long long)g_jobs,
               (unsigned long long)g_left, (unsigned long long)(g_kept_occasional + g_kept_storage),
               (unsigned long long)g_kept_occasional, (unsigned long long)g_mixed, (unsigned long long)g_kept_storage,
               (unsigned long long)g_clears_left, (unsigned long long)g_dispatches_left,
               (unsigned long long)g_dispatches_run);
    if (g_copies_frozen)
        rt_log("vk light (census): %llu copies in steps without a picture read a texture the replay left as it was",
               (unsigned long long)g_copies_frozen);
    if (g_stale_reads)
        rt_log("vk light (census): %llu reads by draws that ran of a texture whose last write was left out",
               (unsigned long long)g_stale_reads);
    memset(&g_c, 0, sizeof g_c);
    memset(&g_set, 0, sizeof g_set);
    memset(g_programs, 0, sizeof g_programs);
    g_jobs = g_left = g_kept_occasional = g_kept_storage = g_mixed = g_clears_left = 0;
    g_dispatches_left = g_dispatches_run = g_copies_frozen = g_stale_reads = 0;
    g_ready = g_off = 0;
}
