// No game inputs. Exercise the driver ABI through the same loader and worker used by the backend.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "base/cfg.h"
#include "selftest.h"
#include "vk/vk_backend.h"
#include "vk/vk_dlss.h"
#include "vk/vk_neural.h"
#include "vk/vk_view_pass.h"

typedef struct {
    const char *key;
    union { unsigned u; float f; void *p; } value;
} Entry;
typedef struct {
    NgxParams abi;
    Entry entries[64];
    unsigned count;
} Params;
struct NgxHandle { unsigned id; };
static struct {
    unsigned allocated, disposed, created, released, shutdowns, queries, evaluations;
    int update, available, hold, deny_create, deny_eval;
    NgxResult init_result;
} fake;
static const ViewInput *expected;
static int want_reset;
static unsigned last_id;

static Entry *entry(NgxParams *params, const char *key) {
    Params *p = (Params *)params;
    for (unsigned i = 0; i < p->count; i++)
        if (!strcmp(p->entries[i].key, key)) return &p->entries[i];
    if (p->count >= sizeof p->entries / sizeof *p->entries) rt_fatal("fake NGX parameter capacity");
    Entry *e = &p->entries[p->count++];
    e->key = key;
    return e;
}

static void set_u(NgxParams *p, const char *k, unsigned n) { entry(p, k)->value.u = n; }
static void set_i(NgxParams *p, const char *k, int n) { set_u(p, k, (unsigned)n); }
static void set_f(NgxParams *p, const char *k, float n) { entry(p, k)->value.f = n; }
static void set_p(NgxParams *p, const char *k, void *v) { entry(p, k)->value.p = v; }
static NgxResult get_i(const NgxParams *p, const char *k, int *out) {
    if (!strcmp(k, "SuperSampling.NeedsUpdatedDriver")) *out = fake.update;
    else if (!strcmp(k, "SuperSampling.Available")) *out = fake.available;
    else if (!strcmp(k, "SuperSampling.FeatureInitResult")) *out = (int)0xbad00001;
    else return 0xbad00010;
    return NGX_SUCCESS;
}
static NgxResult get_u(const NgxParams *p, const char *k, unsigned *out) {
    *out = entry((NgxParams *)p, k)->value.u;
    return NGX_SUCCESS;
}
static NgxResult optimal(NgxParams *p) {
    unsigned w = entry(p, "Width")->value.u, h = entry(p, "Height")->value.u;
    int quality = (int)entry(p, "PerfQualityValue")->value.u;
    fake.queries++;
    set_u(p, "OutWidth", quality == 5 ? w : w - 17);
    set_u(p, "OutHeight", quality == 5 ? h : h - 9);
    return NGX_SUCCESS;
}
static NgxResult get_p(const NgxParams *p, const char *k, void **out) {
    *out = !strcmp(k, "DLSSOptimalSettingsCallback") ? (void *)optimal : NULL;
    return *out ? NGX_SUCCESS : 0xbad00010;
}

#define METHOD(fn) ((void (*)(void))fn)
static void (*const methods[17])(void) = {[NGX_SU] = METHOD(set_u), [NGX_SI] = METHOD(set_i),
    [NGX_SF] = METHOD(set_f), [NGX_SP] = METHOD(set_p), [NGX_GI] = METHOD(get_i),
    [NGX_GU] = METHOD(get_u), [NGX_GP] = METHOD(get_p)};

static NgxResult allocate(NgxParams **out) {
    Params *p = calloc(1, sizeof *p);
    if (!p) return 0xbad0000d;
    p->abi.methods = methods;
    *out = &p->abi;
    fake.allocated++;
    return NGX_SUCCESS;
}
static NgxResult dispose(NgxParams *p) { free(p); fake.disposed++; return NGX_SUCCESS; }
static NgxResult release(NgxHandle *h) { free(h); fake.released++; return NGX_SUCCESS; }
static NgxResult shutdown(VkDevice device, unsigned *remaining) {
    *remaining = 0;
    fake.shutdowns++;
    return NGX_SUCCESS;
}
static NgxResult extensions(unsigned *ni, const char ***ie, unsigned *nd, const char ***de) {
    *ni = *nd = 0;
    return NGX_SUCCESS;
}
static NgxResult init(const char *id, int engine, const char *version, const wchar_t *data, VkInstance inst,
                      VkPhysicalDevice pd, VkDevice dev, PFN_vkGetInstanceProcAddr gi, PFN_vkGetDeviceProcAddr gd,
                      unsigned api, const NgxCommon *info) {
    while (__atomic_load_n(&fake.hold, __ATOMIC_ACQUIRE)) plat_sleep_ns(1000000);
    // DLSS's folder, and DLSS 5's on a PC whose player added that file
    unsigned folders = vk_neural_folder() ? 2 : 1;
    return api == 0x15 && info && info->count == folders && info->paths[folders - 1] ? fake.init_result : 0xbad00005;
}

static NgxResult create(VkCommandBuffer cb, int feature, NgxParams *p, NgxHandle **h) {
    CHECK_EQ(feature, 1);
    CHECK_EQ(entry(p, "Width")->value.u, expected->color.rect.extent.width);
    CHECK_EQ(entry(p, "Height")->value.u, expected->color.rect.extent.height);
    CHECK_EQ(entry(p, "OutWidth")->value.u, expected->output.rect.extent.width);
    CHECK_EQ(entry(p, "OutHeight")->value.u, expected->output.rect.extent.height);
    CHECK_EQ(entry(p, "PerfQualityValue")->value.u, 2);
    CHECK_EQ(entry(p, "DLSS.Hint.Render.Preset.Quality")->value.u, 11);
    CHECK_EQ(entry(p, "DLSS.Enable.Output.Subrects")->value.u, 1);
    unsigned flags = 3 | (expected->exposure_mode == VIEW_AUTO_EXPOSURE ? 64 : 0);
    if (expected->depth_direction == VIEW_NEAR_AT_ONE) flags |= 8;
    CHECK_EQ(entry(p, "DLSS.Feature.Create.Flags")->value.u, flags);
    if (fake.deny_create) return 0xbad00011;
    *h = calloc(1, sizeof **h);
    (*h)->id = ++fake.created;
    return NGX_SUCCESS;
}

static void check_image(NgxParams *p, const char *key, const ViewSurface *s, const char *rect, int writable) {
    NgxImage *im = entry(p, key)->value.p;
    CHECK(im);
    if (!im) return;
    CHECK(im->view == s->view && im->image == s->image && im->format == s->format);
    CHECK_EQ(im->type, 0);
    CHECK_EQ(im->writable, writable);
    CHECK_EQ(im->range.aspectMask, s->aspect);
    CHECK_EQ(im->range.baseMipLevel, s->mip);
    CHECK_EQ(im->range.baseArrayLayer, s->layer);
    CHECK(im->range.layerCount == 1 && im->range.levelCount == 1);
    CHECK(im->width == s->extent.width && im->height == s->extent.height);
    if (rect) {
        char k[80];
        snprintf(k, sizeof k, "%s.Subrect.Base.X", rect);
        CHECK_EQ(entry(p, k)->value.u, s->rect.offset.x);
        snprintf(k, sizeof k, "%s.Subrect.Base.Y", rect);
        CHECK_EQ(entry(p, k)->value.u, s->rect.offset.y);
    }
}
static NgxResult evaluate(VkCommandBuffer cb, const NgxHandle *h, const NgxParams *params, void *progress) {
    NgxParams *p = (NgxParams *)params;
    check_image(p, "Color", &expected->color, "DLSS.Input.Color", 0);
    check_image(p, "Depth", &expected->depth, "DLSS.Input.Depth", 0);
    check_image(p, "MotionVectors", &expected->motion, "DLSS.Input.MV", 0);
    check_image(p, "Output", &expected->output, "DLSS.Output", 1);
    if (expected->exposure_mode == VIEW_EXPOSURE_IMAGE) check_image(p, "ExposureTexture", &expected->exposure, NULL, 0);
    else CHECK(!entry(p, "ExposureTexture")->value.p);
    CHECK_EQ(entry(p, "DLSS.Render.Subrect.Dimensions.Width")->value.u, expected->color.rect.extent.width);
    CHECK_EQ(entry(p, "DLSS.Render.Subrect.Dimensions.Height")->value.u, expected->color.rect.extent.height);
    CHECK(entry(p, "Jitter.Offset.X")->value.f == expected->jitter[0]);
    CHECK(entry(p, "Jitter.Offset.Y")->value.f == expected->jitter[1]);
    CHECK(entry(p, "MV.Scale.X")->value.f == expected->motion_scale[0]);
    CHECK(entry(p, "MV.Scale.Y")->value.f == expected->motion_scale[1]);
    CHECK(entry(p, "DLSS.Pre.Exposure")->value.f == expected->pre_exposure);
    CHECK(entry(p, "Sharpness")->value.f == 0);
    CHECK_EQ(entry(p, "Reset")->value.u, want_reset);
    last_id = h->id;
    fake.evaluations++;
    return fake.deny_eval ? 0xbad00005 : NGX_SUCCESS;
}
static const char *load(NgxLibrary *lib, const char *path, GfxUpscaleWhy *why) {
    if (!strcmp(path, "absent")) { *why = GFX_UPSCALE_WHY_NOT_INSTALLED; return "feature DLL missing"; }
    if (!strcmp(path, "damaged")) { *why = GFX_UPSCALE_WHY_FILES; return "feature DLL damaged"; }
    lib->api = (NgxApi){extensions, init, allocate, allocate, dispose, create, evaluate, release, shutdown};
    return NULL;
}
// What the settings menu reads for DLSS (gfx_upscale.h), through the back end's own table.
static GfxUpscaleStatus menu_status(void) {
    GfxUpscaleStatus st;
    memset(&st, 0x55, sizeof st);
    vk_upscale()->status(GFX_UPSCALER_DLSS, &st);
    return st;
}
static void begin(void) {
    fake.hold = 1;
    CHECK(vk_dlss_prepare(1, load, ""));
    vk_view_start("dlss");
    CHECK(!strcmp(vk_dlss_status(), "initialising"));
    CHECK_EQ(menu_status().state, GFX_UPSCALE_CHECKING);   // the probe is still running: the menu says checking
    __atomic_store_n(&fake.hold, 0, __ATOMIC_RELEASE);
    vk_dlss_join();
}
static void end(void) {
    vk_view_stop();
    vk_dlss_stop();
    CHECK_EQ(fake.allocated, fake.disposed);
    CHECK_EQ(fake.created, fake.released);
}
static ViewSurface surface(uintptr_t id, VkFormat format, unsigned w, unsigned h) {
    return (ViewSurface){.image = (VkImage)id, .view = (VkImageView)(id + 100), .format = format,
        .mip = 1, .layer = 3, .extent = {2560, 1440}, .rect = {{(int)id, (int)id + 3}, {w, h}},
        .aspect = format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT};
}
static int submit(ViewInput *v, int reset) {
    expected = v;
    want_reset = reset;
    return vk_view_scene((VkCommandBuffer)(uintptr_t)1, v);
}
static void frame(void) { vk_view_present(NULL, 0, (ViewSurface){0}, (ViewSurface){0}); }

static void t_fake(Cpu *cpu) {
    char mode[64], preset[64];
    snprintf(mode, sizeof mode, "%s", cfg_str("upscale-quality"));
    snprintf(preset, sizeof preset, "%s", cfg_str("dlss-model"));
    cfg_set("upscale-quality", "quality", "DLSS test");
    cfg_set("dlss-model", "k", "DLSS test");
    memset(&fake, 0, sizeof fake);
    CHECK_EQ(menu_status().state, GFX_UPSCALE_UNCHECKED);   // no probe in this back end yet
    // Each refusal reaches the menu as a class in the player's words (vk-backend.md#the-upscaler-row).
    CHECK(!vk_dlss_prepare(0, load, ""));
    CHECK(strstr(vk_dlss_status(), "non-NVIDIA"));
    GfxUpscaleStatus st = menu_status();
    CHECK(st.state == GFX_UPSCALE_REFUSED && st.why == GFX_UPSCALE_WHY_GPU && !st.drawing);
    vk_dlss_stop();
    CHECK(!vk_dlss_prepare(1, load, "absent"));
    CHECK(strstr(vk_dlss_status(), "DLL missing"));
    st = menu_status();
    CHECK(st.state == GFX_UPSCALE_REFUSED && st.why == GFX_UPSCALE_WHY_NOT_INSTALLED);
    vk_dlss_stop();
    CHECK(!vk_dlss_prepare(1, load, "damaged"));
    CHECK_EQ(menu_status().why, GFX_UPSCALE_WHY_FILES);
    vk_dlss_stop();
    CHECK_EQ(menu_status().state, GFX_UPSCALE_UNCHECKED);   // stopped: no class left over from the last refusal
    fake.init_result = 0xbad0000c;
    begin();
    CHECK(strstr(vk_dlss_status(), "driver out of date"));
    CHECK_EQ(menu_status().why, GFX_UPSCALE_WHY_DRIVER);
    end();
    CHECK_EQ(fake.shutdowns, 0);
    fake.init_result = 0xbad00002;
    begin();
    CHECK(strstr(vk_dlss_status(), "0xbad00002"));
    CHECK_EQ(menu_status().why, GFX_UPSCALE_WHY_OTHER);
    end();
    fake.init_result = NGX_SUCCESS;
    begin();
    CHECK(strstr(vk_dlss_status(), "does not support"));
    CHECK_EQ(menu_status().why, GFX_UPSCALE_WHY_GPU);
    end();
    fake.update = 1;
    begin();
    CHECK(strstr(vk_dlss_status(), "driver out of date"));
    CHECK_EQ(menu_status().why, GFX_UPSCALE_WHY_DRIVER);
    end();
    fake.update = 0;
    fake.available = 1;
    cfg_set("dlss-model", "e", "DLSS test");   // a retired model still named in a settings file: the driver's default
    begin();
    CHECK(!strcmp(vk_dlss_status(), "ready") && !menu_status().model);
    end();
    memset(&fake, 0, sizeof fake);
    fake.init_result = NGX_SUCCESS, fake.available = 1;
    cfg_set("dlss-model", "k", "DLSS test");
    begin();
    CHECK(!strcmp(vk_dlss_status(), "ready"));
    st = menu_status();
    CHECK(st.state == GFX_UPSCALE_READY && st.why == GFX_UPSCALE_WHY_NONE && st.model == 'k' && !st.drawing);
    // The menu's sizes come from NGX's own query, once per quality and output (the fake answers 17 and 9 smaller).
    unsigned asked = fake.queries;
    uint32_t w, h;
    CHECK(vk_upscale()->render_size(GFX_UPSCALER_DLSS, "performance", 1920, 1080, &w, &h));
    CHECK(w == 1903 && h == 1071);
    CHECK(vk_upscale()->render_size(GFX_UPSCALER_DLSS, "performance", 1920, 1080, &w, &h));
    CHECK_EQ(fake.queries, asked + 1);
    CHECK(vk_upscale()->render_size(GFX_UPSCALER_DLSS, "native", 1920, 1080, &w, &h));
    CHECK(w == 1920 && h == 1080);
    CHECK(!vk_upscale()->render_size(GFX_UPSCALER_DLSS, "dlaa", 1920, 1080, &w, &h));   // not a quality any more
    VkExtent2D render;
    CHECK(vk_view_scene_size((VkExtent2D){1920, 1080}, &render));
    CHECK(render.width == 1903 && render.height == 1071);
    ViewInput a = {.camera = 1, .cut = VIEW_CONTINUOUS, .depth_direction = VIEW_NEAR_AT_ONE,
        .domain = VIEW_LINEAR, .storage_output = 1, .submission = 10,
        .color = surface(1, VK_FORMAT_R16G16B16A16_SFLOAT, 1903, 1071),
        .depth = surface(2, VK_FORMAT_D32_SFLOAT, 1903, 1071),
        .motion = surface(3, VK_FORMAT_R16G16_SFLOAT, 1903, 1071),
        .output = surface(4, VK_FORMAT_R16G16B16A16_SFLOAT, 1920, 1080)};
    a.submission += vk_sync_completed();
    uint64_t first_use = a.submission;
    unsigned was = fake.allocated;
    CHECK(!submit(&a, 0));
    CHECK_EQ(fake.allocated, was);
    CHECK_EQ(fake.evaluations, 0);
    a.jitter_known = 1, a.jitter[0] = -.375f, a.jitter[1] = .25f;
    a.motion_convention = VIEW_CURRENT_TO_PREVIOUS, a.motion_scale[0] = 12, a.motion_scale[1] = -6;
    a.exposure_mode = VIEW_AUTO_EXPOSURE, a.pre_exposure = .5f;
    ViewInput unknown = a;
    unknown.domain = VIEW_DOMAIN_UNKNOWN;
    unknown.storage_output = 0;
    CHECK_EQ(vk_view_missing(&vk_view_dlss, &unknown), VIEW_NEEDS_DOMAIN | VIEW_NEEDS_STORAGE);
    unknown.motion_scale[0] = 0;
    unknown.depth.view = VK_NULL_HANDLE;
    CHECK_EQ(vk_view_missing(&vk_view_dlss, &unknown),
             VIEW_NEEDS_DOMAIN | VIEW_NEEDS_STORAGE | VIEW_NEEDS_MOTION_SCALE | VIEW_NEEDS_DEPTH);
    CHECK(!submit(&unknown, 0));
    CHECK_EQ(fake.allocated, was);
    ViewInput b = a;
    b.camera = 2;
    b.exposure_mode = VIEW_EXPOSURE_IMAGE;
    b.exposure = surface(5, VK_FORMAT_R32_SFLOAT, 1, 1);
    b.exposure.extent = (VkExtent2D){1, 1};
    b.exposure.rect.offset = (VkOffset2D){0, 0};
    CHECK(submit(&a, 1));
    CHECK(menu_status().drawing);   // an evaluation recorded: the menu says DLSS draws the scene
    unsigned first = last_id;
    CHECK(submit(&b, 1));
    unsigned second = last_id;
    CHECK(first != second);
    frame();
    a.cut = VIEW_FIRST_AFTER_CUT;
    CHECK(submit(&b, 0));
    CHECK_EQ(last_id, second);
    CHECK(submit(&a, 1));
    CHECK_EQ(last_id, first);
    frame();
    a.cut = VIEW_CONTINUOUS;
    a.color.rect.extent.width = a.depth.rect.extent.width = a.motion.rect.extent.width = 983;
    a.output.rect.extent.width = 1000;
    a.submission++;
    CHECK(submit(&a, 1));
    CHECK(last_id != first && last_id != second);
    frame();
    vk_dlss_collect(first_use - 1);
    CHECK_EQ(fake.released, 0);
    vk_dlss_collect(first_use);
    CHECK_EQ(fake.released, 2);
    end();
    begin();
    CHECK(submit(&a, 1));
    frame();
    fake.deny_eval = 1;
    CHECK(!submit(&a, 0));
    CHECK(strstr(vk_dlss_status(), "evaluate super sampling"));
    end();
    begin();
    fake.deny_create = 1;
    CHECK(!submit(&a, 1));
    CHECK(strstr(vk_dlss_status(), "feature denied"));
    end();
    cfg_set("upscale-quality", mode, "DLSS test");
    cfg_set("dlss-model", preset, "DLSS test");
}

// Real command pool and fence, fake provider. A menu may supply dimensions, never a frame of history.
static void t_warm(Cpu *cpu) {
    if (st_vk_skipped("gfx-vk-dlss-warm")) return;
    char why[512], mode[64], preset[64], prewarm[16], scale[16];
    if (!vk_ctx_init(&(VkCtxOptions){0, cfg_bool("vk-validation"), -1}, why, sizeof why)) {
        rt_say("selftest: DLSS warm-up device: %s", why);
        CHECK(0);
        return;
    }
    uint64_t messages = vk_backend_validation_count();
    snprintf(mode, sizeof mode, "%s", cfg_str("upscale-quality"));
    snprintf(preset, sizeof preset, "%s", cfg_str("dlss-model"));
    snprintf(prewarm, sizeof prewarm, "%s", cfg_str("vk-prewarm"));
    snprintf(scale, sizeof scale, "%s", cfg_str("scene-scale"));
    cfg_set("upscale-quality", "quality", "DLSS test");
    cfg_set("dlss-model", "k", "DLSS test");
    cfg_set("scene-scale", "100", "DLSS test");
    for (int run = 0; run < 10; run++) {
        int late = run >= 5, scenario = run % 5;
        cfg_set("vk-prewarm", scenario == 3 ? "0" : "1", "DLSS test");
        ViewInput v = {.camera = 1, .cut = VIEW_FIRST_AFTER_CUT, .depth_direction = VIEW_NEAR_AT_ZERO,
            .domain = VIEW_LINEAR, .storage_output = 1, .submission = 1, .jitter_known = 1,
            .exposure_mode = VIEW_AUTO_EXPOSURE, .pre_exposure = 1,
            .motion_convention = VIEW_CURRENT_TO_PREVIOUS, .motion_scale = {1, 1},
            .color = surface(1, VK_FORMAT_R16G16B16A16_SFLOAT, 1903, 1071),
            .depth = surface(2, VK_FORMAT_D32_SFLOAT, 1903, 1071),
            .motion = surface(3, VK_FORMAT_R16G16_SFLOAT, 1903, 1071),
            .output = surface(4, VK_FORMAT_R16G16B16A16_SFLOAT, 1920, 1080)};
        expected = &v;
        memset(&fake, 0, sizeof fake);
        fake.hold = fake.available = 1;
        fake.init_result = NGX_SUCCESS;
        fake.deny_create = scenario == 4;
        CHECK(vk_dlss_prepare(1, load, ""));
        vk_view_start("dlss");
        // The first valid extent can arrive on either side of the graphics startup wait.
        vk_view_present(NULL, 0, (ViewSurface){0}, (ViewSurface){0});
        if (late) {
            __atomic_store_n(&fake.hold, 0, __ATOMIC_RELEASE);
            vk_dlss_join();
            CHECK(vk_dlss_ready() && !fake.created);
        }
        vk_view_present(NULL, 0, v.output, (ViewSurface){0});
        vk_view_present(NULL, 0, v.output, (ViewSurface){0});
        __atomic_store_n(&fake.hold, 0, __ATOMIC_RELEASE);
        vk_dlss_join();
        CHECK(vk_dlss_ready());
        CHECK_EQ(fake.created, scenario < 3);
        CHECK(!fake.evaluations && !menu_status().drawing);
        if (scenario != 2) {   // also close with a prepared camera which no draw has taken
            if (scenario == 1) v.depth_direction = VIEW_NEAR_AT_ONE;
            fake.deny_create = 0;
            CHECK(submit(&v, 1));
            CHECK_EQ(fake.created, scenario == 1 ? 2 : 1);
            CHECK_EQ(fake.evaluations, 1);
        }
        end();
    }
    CHECK_EQ(vk_backend_validation_count(), messages);
    vk_ctx_destroy();
    cfg_set("upscale-quality", mode, "DLSS test");
    cfg_set("dlss-model", preset, "DLSS test");
    cfg_set("vk-prewarm", prewarm, "DLSS test");
    cfg_set("scene-scale", scale, "DLSS test");
}

static void t_real(Cpu *cpu) {
    if (st_vk_skipped("gfx-vk-dlss-real")) return;
    char why[512];
    if (!vk_ctx_init(&(VkCtxOptions){0, 0, -1, 1}, why, sizeof why)) {
        rt_say("selftest: DLSS device setup failed: %s", why);
        CHECK(0);
        return;
    }
    vk_view_start("dlss");
    vk_dlss_join();
    if (!strcmp(vk_dlss_status(), "ready")) {
        VkExtent2D size;
        CHECK(vk_view_scene_size((VkExtent2D){1920, 1080}, &size));
        CHECK_EQ(menu_status().state, GFX_UPSCALE_READY);
        // The sizes the menu's Upscaler quality shows, through the back end's table (vk-backend.md#the-upscaler-row).
        const char *const modes[] = {"native", "quality", "balanced", "performance", "ultra-performance"};
        for (unsigned i = 0; i < sizeof modes / sizeof *modes; i++) {
            uint32_t w, h;
            CHECK(vk_upscale()->render_size(GFX_UPSCALER_DLSS, modes[i], 1920, 1080, &w, &h));
            rt_say("selftest: DLSS %s at 1920x1080: NGX render size %ux%u", modes[i], w, h);
        }
    } else {
        rt_say("selftest: gfx-vk-dlss-real skipped: %s", vk_dlss_status());
        CHECK(strstr(vk_dlss_status(), "DLL missing") || strstr(vk_dlss_status(), "non-NVIDIA") ||
              strstr(vk_dlss_status(), "driver") || strstr(vk_dlss_status(), "does not support"));
    }
    vk_view_stop();
    vk_ctx_destroy();
}

const SelfTest st_vk_dlss[] = {
    {"gfx-vk-dlss", NULL, t_fake}, {"gfx-vk-dlss-warm", NULL, t_warm},
    {"gfx-vk-dlss-real", NULL, t_real}, {NULL, NULL, NULL},
};
