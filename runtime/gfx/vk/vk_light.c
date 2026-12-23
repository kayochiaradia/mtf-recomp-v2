// The light replay of steps without a picture (vk_light.h): the rule of vk_light_rule.c applied to the replay.
// doc: docs/dev/reference/frame-pipeline.md#light-replay
//
// A step without a picture (draw_skip.c) still submits everything the game recorded: a step that did not submit lost
// the glyph uploads made in it (letters missing in menus, frame-pipeline.md#steps-without-a-picture). Its jobs arrive
// marked (VkJob.no_picture); the replay leaves out of them
// - every draw and clear into targets the game draws every step (light_steady), and into the window's pictures: the
//   next picture draws them again. Measured (qGrass, a picture every 2 steps, upscaler off; investigation D in
//   frame-pipeline.md#runs-of-steps-without-a-picture): a submission of such a step 0.16 ms of GPU time against 0.99 ms
//   for the others;
// - every dispatch that binds a texture whose content is not what the whole step would give it (light_frozen): run on
//   the last picture's targets, one of them made the game draw a third of its shadow casters in the next step;
//   left out, its outputs keep the last picture's values and the game draws them all.
// It keeps the copies (glyph uploads, the 1x1 texture the game reads back), buffer clears and updates, reports and
// events, draws into targets the game does not draw every step (one-shot textures; the HUD's character portraits, drawn
// every other step), and draws whose program writes storage.
//
// Diagnostics (environment, read once; frame-pipeline.md#diagnostics-of-steps-without-a-picture):
//   MTF_DIAG_LIGHT=0          steps without a picture replay whole (a wrong picture with the rule against without)
//   MTF_DIAG_LIGHT_LOG=path   the census (vk_light_census.c): a row a step of its commands, what was left out, the
//                             targets drawn most
#include "vk_light.h"

#include <stdlib.h>
#include <string.h>

#include "base/log.h"
#include "vk_light_census.h"

enum { PROGRAM_CACHE = 512, SET_MAX = 9 };

static int g_ready, g_off;
// The run's counts, steps without a picture only.
static uint64_t g_jobs, g_left, g_kept_occasional, g_kept_storage, g_mixed, g_clears_left, g_dispatches_left,
    g_dispatches_run;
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
static uint64_t g_settling, g_whole;   // the last step light_settling was true in; jobs replayed whole for it
static struct { uint64_t serial; int writes; } g_programs[PROGRAM_CACHE];

static void init(void) {
    const char *v = getenv("MTF_DIAG_LIGHT");
    g_off = v && *v && atoi(v) == 0;
    if (g_off) rt_log("vk light (diagnostic): MTF_DIAG_LIGHT=0: steps without a picture replay whole");
    if ((v = getenv("MTF_DIAG_LIGHT_LOG")) && *v) light_census_open(v);
    g_ready = 1;
}

void vk_light_job(VkRec *r) {
    if (!g_ready) init();
    const VkJob *j = r->job;
    r->light = !g_off && j->step && j->no_picture;
    if (r->light && g_settling && j->step <= g_settling + 1) r->light = 0, g_whole++;
    g_set.job = ++g_job_count;   // a new job: the window may have shown a texture since (vk_present.c), look again
    g_set.n = -1;
    g_jobs += r->light;
    if (vk_light_census) light_census_job(j->step, j->no_picture);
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
    if (light_settling((const LightTarget *const *)g_set.t, g_set.n, step)) g_settling = step;
}

// doc: docs/dev/reference/frame-pipeline.md#light-replay
int vk_light_draw(VkRec *r) {
    uint64_t step = r->job->step;
    if (!step) return 0;   // a capture's job: steps are not known
    target_set(step);
    int ct = vk_light_census ? light_census_draw(g_set.n ? g_set.v[0] : NULL, g_set.n ? g_set.t[0] : NULL, step) : -1;
    if (!r->light) {
        for (int i = 0; i < g_set.n; i++) light_wrote(g_set.t[i], step);
        return 0;
    }
    int storage = writes_storage(g_st.program), mixed;
    if (!light_leave_draw((const LightTarget *const *)g_set.t, g_set.n, step, storage, &mixed)) {
        for (int i = 0; i < g_set.n; i++) light_wrote(g_set.t[i], step);
        if (storage) g_kept_storage++;
        else g_kept_occasional++;
        g_mixed += mixed;
        if (vk_light_census) light_census_kept(storage, mixed);
        return 0;
    }
    for (int i = 0; i < g_set.n; i++) light_left(g_set.t[i], step);
    g_left++;
    if (vk_light_census) light_census_left(ct);
    return 1;
}

// doc: docs/dev/reference/frame-pipeline.md#light-replay
int vk_light_clear(VkRec *r, const VkTexView *v) {
    uint64_t step = r->job->step;
    if (!step || !v || !v->tex) return 0;
    LightTarget *t = vk_tex_light(v->tex);
    if (r->light && light_leave_clear(t, step)) {
        light_left(t, step);
        g_clears_left++;
        if (vk_light_census) light_census_clear_left();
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
    g_dispatches_left++;
    if (vk_light_census) light_census_dispatch_left(r, step);
    return 1;
}

void vk_light_finish(void) {
    if (!g_ready) return;
    if (g_jobs)
        rt_log("vk light: %llu jobs of steps without a picture: %llu draws left out, %llu run (%llu into targets not "
               "drawn every step, %llu of them also into one drawn every step; %llu for programs that write storage); "
               "%llu clears left out; %llu dispatches left out, %llu run", (unsigned long long)g_jobs,
               (unsigned long long)g_left, (unsigned long long)(g_kept_occasional + g_kept_storage),
               (unsigned long long)g_kept_occasional, (unsigned long long)g_mixed, (unsigned long long)g_kept_storage,
               (unsigned long long)g_clears_left, (unsigned long long)g_dispatches_left,
               (unsigned long long)g_dispatches_run);
    if (g_whole)
        rt_log("vk light: %llu jobs of steps without a picture replayed whole: the game had just come back to the scene",
               (unsigned long long)g_whole);
    light_census_finish();
    memset(&g_set, 0, sizeof g_set);
    memset(g_programs, 0, sizeof g_programs);
    g_jobs = g_left = g_kept_occasional = g_kept_storage = g_mixed = g_clears_left = 0;
    g_dispatches_left = g_dispatches_run = g_settling = g_whole = 0;
    g_ready = g_off = 0;
}
