// Synthetic per-view histories and the pictures presented by off and copy when replaying the capture of test_vk.c.
// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "replay/replay.h"
#include "selftest.h"
#include "test_vk_view.h"
#include "vk/vk_view_pass.h"

static const GfxBackend *view_original;

static uint32_t view_pixel(uint32_t id, int x, int y) {
    uint32_t rgba = 0;
    GfxTexels pixel = {id, {x, y, 0, 1, 1, 1}, (uint8_t *)&rgba};
    view_original->read_texels(&pixel);
    return rgba;
}

static void view_check_present(const GfxPresent *p) {
    view_original->present(p);
    if (p->frame == 6) {
        CHECK_EQ(view_pixel(32, 719, 404), 0xff00ff00);
        CHECK_EQ(view_pixel(33, 719, 404), 0x3e800000);
        return;
    }
    CHECK_EQ(view_pixel(V_WINDOW, 0, 0), 0xff00ff00);
    CHECK_EQ(view_pixel(V_Z0, 6, 6), 0x3e800000);
    if (p->frame > 1) CHECK_EQ(view_pixel(V_WINDOW, 63, 31), 0xffff0000);
    if (p->frame == 3 || p->frame == 7) {
        CHECK_EQ(view_pixel(V_Z1, 14, 14), 0x3f400000);
        CHECK_EQ(view_pixel(V_WINDOW, 6, 6), 0x400000ff);
        CHECK_EQ(view_pixel(V_WINDOW, 9, 9), 0xffffff00);
    }
}

static void copy_known_view(void *arg) {
    unsigned camera = *(unsigned *)arg;
    VkRect2D active = camera == 3 ? (VkRect2D){{12, 12}, {12, 12}} : (VkRect2D){{0, 0}, {32, 32}};
    const VkTexView *color = vk_tex_view(V_SCENE, NULL, "synthetic view");
    const VkTexView *depth = vk_tex_view(camera == 1 ? V_Z0 : V_Z1, NULL, "synthetic depth");
    const VkTexView *output = vk_tex_view(V_POST, NULL, "synthetic output");
    CHECK(color && depth && output);
    if (!color || !depth || !output) return;
    ViewSession session = {0};
    ViewInput v = {.color = vk_view_surface(color, active), .depth = vk_view_surface(depth, active),
                   .output = vk_view_surface(output, active), .camera = camera, .cut = VIEW_FIRST_AFTER_CUT,
                   .family = camera == 3 ? VIEW_INSET : VIEW_SCENE,
                   .domain = camera == 3 ? VIEW_AFTER_TONE_MAP : VIEW_LINEAR,
                   .depth_compare = VK_COMPARE_OP_ALWAYS, .min_depth = camera == 3 ? 0.75f : 0.25f, .max_depth = 1};
    VkCommandBuffer cb = vk_sync_one_shot_begin();
    vk_exec_barrier(cb);
    CHECK(vk_view_evaluate(&session, &vk_view_copy, cb, &v));
    vk_exec_barrier(cb);
    vk_sync_one_shot_end(cb);
    vk_view_close(&session);
}

static void submit_known_view(const GfxSubmit *submit) {
    view_original->submit(submit);
    if (submit->queue >= 101 && submit->queue <= 103 && vk_view_observing()) {
        unsigned camera = (unsigned)(submit->queue - 100);
        vk_sync_on_replay(copy_known_view, &camera);
    }
}

static void mark_test_composite(void *unused) {
    VkShader *fs = vk_shader_get(V_COMPOSITE_FS);
    CHECK(fs && fs->module);
    if (fs) fs->game_composite = 1;
}

static void view_shader(const GfxShader *s) {
    view_original->shader(s);
    // The fixture supplies the classification normally supplied by vk_fxaa_interface for the measured shader.
    if (s->id == V_COMPOSITE_FS) vk_sync_on_replay(mark_test_composite, NULL);
}

static const char *view_folder_tag = "";   // set for the replay run with the temporal census on

static int view_replay(const char *setting, char *dir, size_t cap, ViewCounts *counts) {
    char name[64], path[1100], why[512];
    snprintf(name, sizeof name, "vk-view-%s%s", setting, view_folder_tag);
    CHECK(st_folder(name, dir, cap) && plat_mkdir_p(dir));
    snprintf(path, sizeof path, "%s/views.nvncap", dir);
    CHECK(st_vk_view_capture(path, dir, !strcmp(setting, "copy")));
    cfg_set("upscaler", setting, "view self-test");
    gfx_host_set(replay_host());
    VkConfig cfg = {cfg_bool("vk-validation"), (int)cfg_int("vk-device"), 0, 0, dir, dir, 0, dir,
                    "1-7", dir, "view", "."};
    cfg.upscalers = 1;   // probe installed engines as in the game
    const GfxBackend *be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (!be) { rt_say("selftest: view replay: %s", why); return 0; }
    GfxBackend fixture = *be;
    view_original = be;
    fixture.shader = view_shader;
    fixture.present = view_check_present;
    if (!strcmp(setting, "copy")) fixture.submit = submit_known_view;
    ReplayStats st;
    uint64_t before = vk_backend_validation_count();
    CHECK_EQ(replay_run(path, &fixture, &(ReplayOptions){0}, &st, why, sizeof why), 0);
    CHECK_EQ(st.frames, 7);
    CHECK_EQ(vk_backend_validation_count(), before);
    *counts = vk_view_counts();
    return 1;
}

static void t_vk_view_replay(Cpu *c) {
    if (st_vk_skipped("gfx-vk-view-replay")) return;
    char was[32], previous_path[2048], fsr_path[2048], dir[5][1000], path[1100];
    snprintf(previous_path, sizeof previous_path, "%s", cfg_str("vk-dlss-path"));
    snprintf(fsr_path, sizeof fsr_path, "%s", cfg_str("vk-fsr-path"));
    cfg_set("vk-fsr-path", "missing-test-directory", "view self-test");
    cfg_set("vk-dlss-path", "missing-test-library", "view self-test");
    snprintf(was, sizeof was, "%s", cfg_str("upscaler"));
    cfg_set("upscaler", "game", "view self-test");
    // With final SMAA enabled the Off pictures deliberately differ. Check the unfiltered attachment
    // in view_check_present in every case and compare screenshots only for equivalent settings.
    int final_smaa = vk_smaa_level() && !vk_scene_smaa();
    ViewCounts off, copy, dlss, fsr, no_aa;
    if (view_replay("game", dir[0], sizeof dir[0], &off) && view_replay("copy", dir[1], sizeof dir[1], &copy) &&
        view_replay("dlss", dir[2], sizeof dir[2], &dlss) && view_replay("fsr", dir[3], sizeof dir[3], &fsr) &&
        // This fixture marks a composite but never emits UVs. Even with AA disabled it needs its own sampler.
        view_replay("off", dir[4], sizeof dir[4], &no_aa)) {
        CHECK_EQ(no_aa.copies, 0);
        CHECK_EQ(fsr.copies, 0);
        CHECK_EQ(dlss.copies, 0);
        CHECK_EQ(off.copies, 0);
        CHECK_EQ(copy.copies, 4);
        CHECK_EQ(copy.scene, 8);
        CHECK_EQ(copy.inset, 1);
        CHECK_EQ(copy.untouched[VIEW_LATER_WRITE], 1);
        CHECK_EQ(copy.untouched[VIEW_WINDOW_READ], 1);
        CHECK_EQ(copy.untouched[VIEW_SEQUENCE], 2);
        for (int f = 1; f <= 7; f++) {
            uint64_t size;
            snprintf(path, sizeof path, "%s/view-f%05d.png", dir[0], f);
            uint8_t *original = plat_file_read(path, &size);
            for (unsigned k = 1; k < (final_smaa ? 4u : 5u); k++) {
                uint64_t other_size;
                snprintf(path, sizeof path, "%s/view-f%05d.png", dir[k], f);
                uint8_t *other = plat_file_read(path, &other_size);
                CHECK(original && other && size && size == other_size && !memcmp(original, other, size));
                free(other);
            }
            free(original);
        }
    }
    // The census is an observer: the same capture with it on gives the same pictures as with it off, and it did
    // record (its file exists), so the comparison is not of two runs with the census silently closed.
    if (dir[0][0]) {
        char census[1100], on[1000];
        ViewCounts counted;
        if (!*log_path()) CHECK(log_open(dir[0], "view-census"));
        snprintf(census, sizeof census, "%.*s-temporal-facts.tsv", (int)strlen(log_path()) - 4, log_path());
        remove(census);
        view_folder_tag = "-census";
        cfg_set("vk-temporal-facts", "1", "view self-test");
        cfg_set("upscaler", "game", "view self-test");
        int ran = view_replay("game", on, sizeof on, &counted);
        cfg_set("vk-temporal-facts", "0", "view self-test");
        view_folder_tag = "";
        uint64_t census_size;
        uint8_t *table = plat_file_read(census, &census_size);
        CHECK(ran && table && census_size > 1000);
        free(table);
        for (int f = 1; ran && f <= 7; f++) {
            uint64_t size, other_size;
            snprintf(path, sizeof path, "%s/view-f%05d.png", dir[0], f);
            uint8_t *original = plat_file_read(path, &size);
            snprintf(path, sizeof path, "%s/view-f%05d.png", on, f);
            uint8_t *other = plat_file_read(path, &other_size);
            CHECK(original && other && size && size == other_size && !memcmp(original, other, size));
            free(original);
            free(other);
        }
    }
    gfx_host_set(NULL);
    cfg_set("vk-fsr-path", fsr_path, "view self-test");
    cfg_set("vk-dlss-path", previous_path, "view self-test");
    cfg_set("upscaler", was, "view self-test");
}

// A stateful provider exposes the lifecycle that stateless copy cannot exercise. The fixtures share image
// handles, switch evaluation order and change size without changing camera identity.
typedef struct {
    unsigned made, destroyed, resets, evaluated;
    uint64_t retired;
} HistoryProbe;
static HistoryProbe probe[2];

static int history_init(const ViewInput *v, void **state) {
    HistoryProbe *p = &probe[v->camera - 1];
    p->made++;
    *state = p;
    return 1;
}
static void history_reset(void *state) { ((HistoryProbe *)state)->resets++; }
static void history_destroy(void *state, uint64_t last) {
    HistoryProbe *p = state;
    p->destroyed++;
    p->retired = last;
}
static int history_eval(void *state, VkCommandBuffer cb, const ViewInput *v) {
    HistoryProbe *p = state;
    CHECK(p == &probe[v->camera - 1]);
    p->evaluated++;
    return 1;
}

// Returning from a short inset can reuse only the complete original camera, always reset.
// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
static void returns_to_court(const ViewProvider *provider, ViewInput v) {
    for (int i = 0; i < 6; i++) {
        memset(probe, 0, sizeof probe);
        ViewSession s = {.window = v.output.rect.extent};
        ViewInput full = v;
        CHECK(vk_view_evaluate(&s, provider, NULL, &full));
        vk_view_end_frame(&s);
        if (i == 0) {
            ViewInput small = full;
            small.color.rect.extent = small.depth.rect.extent = small.output.rect.extent = (VkExtent2D){320, 180};
            small.submission++;
            CHECK(vk_view_evaluate(&s, provider, NULL, &small));
        }
        vk_view_end_frame(&s);
        CHECK(s.idle.provider == provider);
        s.completed = i == 2 ? v.submission - 1 : v.submission + 1;
        if (i == 3) full.depth_direction = VIEW_NEAR_AT_ZERO;
        if (i == 4) {
            for (int j = 0; j < VK_VIEW_KEEP_FRAMES; j++) vk_view_end_frame(&s);
            CHECK_EQ(probe[0].destroyed, 1);
            CHECK_EQ(probe[0].retired, v.submission);
        }
        if (i == 5) full.camera = 2;
        full.submission += 2;
        CHECK(vk_view_evaluate(&s, provider, NULL, &full));
        CHECK_EQ(s.reused, i < 2);
        CHECK_EQ(probe[0].resets, i < 2);
        CHECK_EQ(probe[0].made + probe[1].made, i == 1 ? 1 : 2);
        CHECK(!s.idle.provider);
        vk_view_end_frame(&s);
        vk_view_end_frame(&s);
        vk_view_close(&s);
        CHECK_EQ(probe[0].destroyed, probe[0].made);
        CHECK_EQ(probe[1].destroyed, probe[1].made);
        CHECK_EQ(probe[full.camera - 1].retired, full.submission);
    }
}

// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
static void t_vk_view_history(Cpu *cpu) {
    ViewSession session = {0};
    ViewProvider provider = vk_view_copy;
    provider.needs_history = 1;
    provider.init = history_init, provider.reset = history_reset;
    provider.destroy = history_destroy, provider.evaluate = history_eval;
    memset(probe, 0, sizeof probe);
    ViewSurface color = {.image = (VkImage)(uintptr_t)1, .format = VK_FORMAT_R8G8B8A8_SRGB,
                         .extent = {960, 540}, .rect = {{0, 0}, {720, 405}}, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    ViewInput a = {.color = color, .depth = color, .output = color, .domain = VIEW_LINEAR, .camera = 1,
                   .cut = VIEW_CONTINUOUS, .depth_direction = VIEW_NEAR_AT_ONE, .depth_compare = VK_COMPARE_OP_GREATER,
                   .max_depth = 1, .submission = 4};
    a.depth.image = (VkImage)(uintptr_t)2, a.depth.format = VK_FORMAT_D32_SFLOAT, a.depth.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    a.output.image = (VkImage)(uintptr_t)3, a.output.format = VK_FORMAT_R8G8B8A8_UNORM;
    ViewProvider temporal = provider;
    temporal.requirements = VIEW_NEEDS_DEPTH_DIRECTION | VIEW_NEEDS_MOTION | VIEW_NEEDS_JITTER | VIEW_NEEDS_EXPOSURE;
    unsigned absent = VIEW_NEEDS_MOTION | VIEW_NEEDS_MOTION_SCALE | VIEW_NEEDS_MOTION_CONVENTION |
                      VIEW_NEEDS_EXPOSURE | VIEW_NEEDS_PRE_EXPOSURE;
    CHECK_EQ(vk_view_missing(&temporal, &a), absent | VIEW_NEEDS_JITTER);
    a.jitter_known = 1;
    CHECK_EQ(vk_view_missing(&temporal, &a), absent);
    ViewInput b = a;
    b.camera = 2, b.family = VIEW_INSET;
    CHECK(vk_view_evaluate(&session, &provider, NULL, &a));
    CHECK(vk_view_evaluate(&session, &provider, NULL, &b));
    vk_view_end_frame(&session);
    session.held = 1;   // behind the settings menu: neither view is drawn, both histories stay
    for (int i = 0; i < 2 * VK_VIEW_KEEP_FRAMES; i++) vk_view_end_frame(&session);
    session.held = 0;
    CHECK_EQ(probe[0].destroyed + probe[1].destroyed, 0);
    b.submission = a.submission = 8;
    a.cut = VIEW_FIRST_AFTER_CUT;
    CHECK(vk_view_evaluate(&session, &provider, NULL, &b));
    CHECK(vk_view_evaluate(&session, &provider, NULL, &a));
    CHECK(!vk_view_evaluate(&session, &provider, NULL, &a));
    CHECK_EQ(probe[0].resets, 1);
    CHECK_EQ(probe[1].resets, 0);
    vk_view_end_frame(&session);
    a.cut = VIEW_CONTINUOUS, a.submission = 9;
    a.color.rect.extent = a.depth.rect.extent = a.output.rect.extent = (VkExtent2D){640, 360};
    CHECK(vk_view_evaluate(&session, &provider, NULL, &a));
    CHECK_EQ(probe[0].made, 2);
    CHECK_EQ(probe[0].retired, 8);
    CHECK_EQ(probe[0].resets, 1);
    vk_view_end_frame(&session);   // inset left the frame
    CHECK_EQ(probe[1].destroyed, 1);
    CHECK_EQ(probe[1].retired, 8);
    vk_view_close(&session);
    CHECK_EQ(probe[0].retired, 9);
    CHECK_EQ(probe[0].made, probe[0].destroyed);
    CHECK_EQ(probe[1].made, probe[1].destroyed);
    CHECK(vk_view_evaluate(&session, &provider, NULL, &a));   // restarted
    CHECK_EQ(probe[0].made, 3);
    vk_view_end_frame(&session);
    a.cut = VIEW_CUT_UNKNOWN;
    CHECK(!vk_view_evaluate(&session, &provider, NULL, &a));
    CHECK_EQ(probe[0].destroyed, 3);
    a.cut = VIEW_CONTINUOUS;
    returns_to_court(&provider, a);
    a.camera = 0;
    CHECK(!vk_view_supported(&provider, &a));
    CHECK(vk_view_supported(&vk_view_copy, &a));
    a.output.rect.extent.width++;
    CHECK(!vk_view_supported(&vk_view_copy, &a));
    vk_view_close(&session);
}

const SelfTest st_vk_view[] = {
    {"gfx-vk-view-replay", NULL, t_vk_view_replay},
    {"gfx-vk-view-history", NULL, t_vk_view_history},
    {NULL, NULL, NULL},
};
