// Synthetic camera frames exercise the public FidelityFX call boundary without a vendor library or GPU.
#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "base/cfg.h"
#include "selftest.h"
#include "vk/vk_backend.h"
#include "vk/vk_fsr.h"
#include "vk/vk_fsr_internal.h"
#include "vk/vk_view_pass.h"

typedef struct { unsigned serial; FfxCreate *desc; } History;
static struct {
    int missing, deny_create, deny_dispatch, bad_version, empty, invalid_size, hold;
    unsigned nversions, creates, destroys, queries, evaluations, mode, last;
    unsigned flags;
    VkExtent2D render, output;
} fake;
static const ViewInput *expected;
static bool expect_reset;
static ViewSession session;
static unsigned barrier_calls;
static const uint64_t ids[] = {0x971a, 0x6712, 0x354a};
static const char *const names[] = {"3.1.6", "4.1.2", "4.1.2 INT8"};

static void check_extent(VkExtent2D size, VkExtent2D want) {
    CHECK_EQ(size.width, want.width);
    CHECK_EQ(size.height, want.height);
}

static uint32_t query(void **ctx, FfxHeader *header) {
    if (header->type == FFX_VERSIONS) {
        FfxVersions *q = (FfxVersions *)header;
        CHECK(!ctx && !header->next && q->effect == FFX_UPSCALE);
        CHECK(q->device->device == g_vk.dev && q->device->physical == g_vk.pd &&
              q->device->get_proc == vkGetDeviceProcAddr);
        if (q->ids && q->names) {
            CHECK_EQ(*q->count, fake.nversions);
            for (unsigned i = 0; i < fake.nversions; i++) { q->ids[i] = ids[i]; q->names[i] = names[i]; }
        }
        *q->count = fake.empty ? 0 : fake.nversions;
        return 0;
    }
    CHECK(ctx && *ctx);
    if (!ctx || !*ctx) return 6;
    if (header->type == FFX_PROVIDER) {
        FfxProvider *p = (FfxProvider *)header;
        unsigned index = fake.nversions > 1;
        p->id = fake.bad_version ? 999 : ids[index];
        p->name = names[index];
        return 0;
    }
    CHECK_EQ(header->type, FFX_SIZE);
    FfxSize *q = (FfxSize *)header;
    CHECK_EQ(q->mode, fake.mode);
    *q->render_width = fake.invalid_size ? 0 : q->width - q->mode * 7;
    *q->render_height = q->height - q->mode * 3;
    fake.queries++;
    return 0;
}
static uint32_t create(void **out, FfxHeader *header, const void *alloc) {
    while (__atomic_load_n(&fake.hold, __ATOMIC_ACQUIRE) == 2) plat_sleep_ns(1000000);
    CHECK(!alloc && !*out && header->type == FFX_UPSCALE);
    FfxCreate *c = (FfxCreate *)header;
    FfxVersion *v = (FfxVersion *)c->h.next;
    CHECK(v->h.type == FFX_API_VERSION && v->version == FFX_SDK);
    FfxOverride *o = (FfxOverride *)v->h.next;
    CHECK(o->h.type == FFX_OVERRIDE && o->id == ids[fake.nversions > 1]);
    FfxBackend *b = (FfxBackend *)o->h.next;
    CHECK(b->h.type == FFX_BACKEND && !b->h.next && !c->message);
    CHECK(b->device.device == g_vk.dev && b->device.physical == g_vk.pd && b->device.get_proc == vkGetDeviceProcAddr);
    if (fake.deny_create) return 3;
    History *h = calloc(1, sizeof *h);
    if (!h) return 5;
    h->desc = c;
    h->serial = ++fake.creates;
    fake.flags = c->flags;
    fake.render = c->render;
    fake.output = c->output;
    *out = h;
    return 0;
}
static uint32_t destroy(void **ctx, const void *alloc) {
    History *h = *ctx;
    CHECK(h && !alloc && h->desc->h.type == FFX_UPSCALE);   // creation chain still lives
    free(h);
    *ctx = NULL;
    fake.destroys++;
    return 0;
}
static void image(FfxResource r, const ViewSurface *s, unsigned format, unsigned usage) {
    CHECK(r.image == (void *)s->image);
    if (!s->image) { CHECK(!r.type && !r.format && !r.state); return; }
    CHECK_EQ(r.type, FFX_TEXTURE2D);
    CHECK_EQ(r.format, format);
    CHECK_EQ(r.usage, usage);
    CHECK_EQ(r.state, usage == FFX_STORAGE ? FFX_UAV : FFX_COMPUTE_READ);
    CHECK(r.depth == 1 && r.mips == 1 && !r.flags);
    check_extent((VkExtent2D){r.width, r.height}, s->rect.extent);
    CHECK(!s->rect.offset.x && !s->rect.offset.y);
}
static VKAPI_ATTR void VKAPI_CALL barriers(VkCommandBuffer cb, const VkDependencyInfo *dep) {
    bool entering = !(barrier_calls++ % 2);
    CHECK_EQ((uintptr_t)cb, 17);
    const ViewInput *v = expected;
    CHECK_EQ(dep->imageMemoryBarrierCount, 4u + !!v->reactive.image + !!v->transparency.image + !!v->exposure.image);
    for (unsigned i = 0; i < dep->imageMemoryBarrierCount; i++) {
        const VkImageMemoryBarrier2 *b = &dep->pImageMemoryBarriers[i];
        VkImageLayout layout = b->image == v->output.image ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        CHECK_EQ(b->oldLayout, entering ? VK_IMAGE_LAYOUT_GENERAL : layout);
        CHECK_EQ(b->newLayout, entering ? layout : VK_IMAGE_LAYOUT_GENERAL);
        CHECK_EQ(b->subresourceRange.aspectMask, b->image == v->depth.image ? VK_IMAGE_ASPECT_DEPTH_BIT :
                                                                             VK_IMAGE_ASPECT_COLOR_BIT);
    }
}
static uint32_t dispatch(void **ctx, FfxHeader *header) {
    FfxDispatch *d = (FfxDispatch *)header;
    const ViewInput *v = expected;
    CHECK(barrier_calls % 2 == 1);
    unsigned rgba = v->domain == VIEW_LINEAR ? FFX_RGBA16F : FFX_RGBA8;
    CHECK(header->type == FFX_DISPATCH && !header->next && d->cb == (VkCommandBuffer)(uintptr_t)17);
    image(d->color, &v->color, rgba, 0);
    image(d->depth, &v->depth, FFX_R32F, FFX_DEPTH);
    image(d->motion, &v->motion, FFX_RG16F, 0);
    image(d->exposure, &v->exposure, FFX_R32F, 0);
    image(d->reactive, &v->reactive, FFX_R8, 0);
    image(d->transparency, &v->transparency, FFX_R8, 0);
    image(d->output, &v->output, rgba, FFX_STORAGE);
    check_extent(d->render_size, v->color.extent);
    check_extent(d->output_size, v->output.extent);
    CHECK(d->sharpen && d->sharpness == .37f);
    CHECK(d->reset == expect_reset && d->delta_ms == v->delta_ms && d->pre_exposure == v->pre_exposure);
    CHECK(d->motion_scale[0] == v->motion_scale[0] && d->motion_scale[1] == v->motion_scale[1]);
    CHECK(d->jitter[0] == v->jitter[0] && d->jitter[1] == v->jitter[1]);
    CHECK(d->vertical_fov == v->vertical_fov && d->meters == v->meters_per_unit);
    float far = v->planes == VIEW_INFINITE_FAR ? FLT_MAX : v->far_plane;
    CHECK(d->near_plane == (v->depth_direction == VIEW_NEAR_AT_ONE ? far : v->near_plane));
    CHECK(d->far_plane == (v->depth_direction == VIEW_NEAR_AT_ONE ? v->near_plane : far));
    CHECK_EQ(d->flags, v->domain == VIEW_LINEAR ? 0 : FFX_SRGB);
    fake.last = ((History *)*ctx)->serial;
    fake.evaluations++;
    return fake.deny_dispatch ? 3 : 0;
}
static const char *load(FfxLibrary *lib, const char *directory, GfxUpscaleWhy *why) {
    while (__atomic_load_n(&fake.hold, __ATOMIC_ACQUIRE)) plat_sleep_ns(1000000);
    if (fake.missing) { *why = GFX_UPSCALE_WHY_NOT_INSTALLED; return "AMD runtime pair missing"; }
    *lib = (FfxLibrary){create, destroy, query, dispatch};
    return NULL;
}
// What the settings menu reads for FSR (gfx_upscale.h), through the back end's own table.
static GfxUpscaleStatus menu_status(void) {
    GfxUpscaleStatus st;
    memset(&st, 0x55, sizeof st);
    vk_upscale()->status(GFX_UPSCALER_FSR, &st);
    return st;
}
static void begin(void) {
    __atomic_store_n(&fake.hold, 1, __ATOMIC_RELEASE);
    vk_fsr_probe(load, 1);
    CHECK(!strcmp(vk_fsr_status(), "probing FidelityFX"));
    GfxUpscaleStatus st = menu_status();
    CHECK(st.state == GFX_UPSCALE_CHECKING && !st.version[0]);   // the probe is still running: the menu says checking
    __atomic_store_n(&fake.hold, 0, __ATOMIC_RELEASE);
    vk_fsr_join();
}
static void end(void) {
    vk_view_close(&session);
    vk_fsr_stop();
    CHECK_EQ(fake.creates, fake.destroys);
}
static ViewSurface surface(unsigned id, VkFormat f, VkExtent2D size) {
    return (ViewSurface){.image = (VkImage)(uintptr_t)id, .view = (VkImageView)(uintptr_t)(100 + id),
        .format = f, .aspect = f == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
        .extent = size, .rect = {{0, 0}, size}, .whole_image = 1};
}
static ViewInput camera(unsigned id, VkExtent2D output) {
    VkExtent2D render = {0};
    CHECK(vk_view_fsr.render_size(output, &render));
    unsigned first = id * 10;
    return (ViewInput){.camera = id, .cut = VIEW_CONTINUOUS, .submission = 12,
        .color = surface(first, VK_FORMAT_R16G16B16A16_SFLOAT, render),
        .depth = surface(first+1, VK_FORMAT_D32_SFLOAT, render), .motion = surface(first+2, VK_FORMAT_R16G16_SFLOAT, render),
        .output = surface(first+3, VK_FORMAT_R16G16B16A16_SFLOAT, output), .storage_output = 1,
        .domain = VIEW_LINEAR, .exposure_mode = VIEW_AUTO_EXPOSURE, .pre_exposure = 1.25f,
        .depth_direction = VIEW_NEAR_AT_ONE, .planes = VIEW_INFINITE_FAR, .near_plane = .05f,
        .vertical_fov = 1.2f, .meters_per_unit = .01f, .delta_ms = 15.75f,
        .motion_convention = VIEW_CURRENT_TO_PREVIOUS, .motion_scale = {321, -123},
        .jitter_known = 1, .jitter = {-.25f, .125f}};
}
static int submit(const ViewInput *v, bool reset) {
    expected = v;
    expect_reset = reset;
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)17;
    if (vk_view_evaluate(&session, &vk_view_fsr, cb, v)) return 1;
    if (!vk_fsr_ready()) return 0;
    vk_fsr_join();   // the test can wait; production polls on the next scene
    return vk_view_evaluate(&session, &vk_view_fsr, cb, v);
}

static void cameras(void) {
    unsigned initial = fake.creates;
    CHECK(!submit(&(ViewInput){0}, true));
    ViewInput a = camera(1, (VkExtent2D){927, 543});
    ViewInput bad = a;
    bad.motion_convention = VIEW_MOTION_UNKNOWN;
    CHECK(!submit(&bad, true));
    bad = a;
    bad.motion.rect.offset.x++;
    bad.motion.extent.width++;
    CHECK(!submit(&bad, true));
    bad = a;
    bad.planes = VIEW_PLANES_UNKNOWN;
    bad.delta_ms = 0;
    CHECK_EQ(vk_view_missing(&vk_view_fsr, &bad), VIEW_NEEDS_PROJECTION | VIEW_NEEDS_FRAME_TIME);
    CHECK(!submit(&bad, true));
    CHECK_EQ(fake.creates, initial);
    CHECK(submit(&a, true));
    unsigned first = fake.last;
    CHECK_EQ(fake.flags, FFX_HDR | FFX_INVERTED | FFX_INFINITE | FFX_AUTO_EXPOSURE);
    check_extent(fake.render, a.color.extent);
    check_extent(fake.output, a.output.extent);
    ViewInput b = camera(2, (VkExtent2D){701, 377});
    b.domain = VIEW_AFTER_TONE_MAP;
    b.color.format = b.output.format = VK_FORMAT_R8G8B8A8_UNORM;
    b.perceptual_srgb = 1;
    b.exposure_mode = VIEW_EXPOSURE_IMAGE;
    b.exposure = surface(71, VK_FORMAT_R32_SFLOAT, (VkExtent2D){1, 1});
    b.reactive = surface(72, VK_FORMAT_R8_UNORM, b.color.extent);
    b.transparency = surface(73, VK_FORMAT_R8_UNORM, b.color.extent);
    b.planes = VIEW_FINITE_FAR, b.far_plane = 500, b.depth_direction = VIEW_NEAR_AT_ZERO;
    CHECK(submit(&b, true));
    unsigned second = fake.last;
    CHECK(first != second);
    CHECK_EQ(fake.flags, FFX_NONLINEAR);
    vk_view_end_frame(&session);
    a.cut = VIEW_FIRST_AFTER_CUT;
    CHECK(submit(&a, true));
    CHECK_EQ(fake.last, first);
    CHECK(submit(&b, false));
    CHECK_EQ(fake.last, second);
    vk_view_end_frame(&session);
    a = camera(1, (VkExtent2D){825, 609});
    CHECK(submit(&a, true));
    CHECK(fake.last != first && fake.last != second);
    vk_view_end_frame(&session);
    unsigned before = fake.destroys;
    vk_fsr_collect(11);
    CHECK_EQ(fake.destroys, before);
    vk_fsr_collect(12);
    CHECK_EQ(fake.destroys, before + 2);
    fake.deny_dispatch = 1;
    CHECK(!submit(&a, false));
    CHECK(strstr(vk_fsr_status(), "dispatch refused"));
    fake.deny_dispatch = 0;
}

// Retiring a camera under construction must never wait on the render thread or release the worker's storage.
static void pending_retirement(void) {
    ViewInput a = camera(1, (VkExtent2D){881, 509}), b = camera(2, (VkExtent2D){703, 411});
    unsigned created = fake.creates, destroyed = fake.destroys, evaluations = fake.evaluations;
    __atomic_store_n(&fake.hold, 2, __ATOMIC_RELEASE);
    CHECK(!vk_view_evaluate(&session, &vk_view_fsr, NULL, &a));
    CHECK(!vk_view_evaluate(&session, &vk_view_fsr, NULL, &b));
    vk_view_end_frame(&session);
    vk_view_end_frame(&session);
    vk_fsr_collect(0);
    CHECK_EQ(fake.creates, created);
    CHECK_EQ(fake.evaluations, evaluations);
    __atomic_store_n(&fake.hold, 0, __ATOMIC_RELEASE);
    vk_fsr_join();
    CHECK_EQ(fake.creates, created + 1);
    CHECK_EQ(fake.destroys, destroyed + 1);
}

// Only the first complete matching view may take a prepared context. No dummy images go to AMD.
// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
static void first_camera(void) {
    VkExtent2D size = {1024, 640};
    for (int i = 0; i < 7; i++) {
        ViewInput v = camera(1, i == 1 ? (VkExtent2D){900, 576} : size);
        if (i != 4) v.depth_direction = VIEW_NEAR_AT_ZERO;
        if (i == 6) v.planes = VIEW_FINITE_FAR, v.far_plane = 700;
        unsigned before = fake.creates, calls = fake.evaluations;
        uint64_t pending = session.pending;
        fake.deny_create = i == 2;
        if (i == 5) __atomic_store_n(&fake.hold, 2, __ATOMIC_RELEASE);
        int started = vk_view_prepare(&session, &vk_view_fsr, size);
        if (i != 5) vk_fsr_join();
        CHECK(started);
        CHECK(!vk_view_prepare(&session, &vk_view_fsr, size));
        CHECK_EQ(fake.evaluations, calls);
        fake.deny_create = 0;
        if (i == 5) {
            // A slow builder can be retired before the first real frame. Neither collect nor
            // evaluation waits for it, or this test would hang.
            CHECK(!vk_view_evaluate(&session, &vk_view_fsr, NULL, &v));
            vk_view_close(&session);
            vk_fsr_collect(0);
            __atomic_store_n(&fake.hold, 0, __ATOMIC_RELEASE);
            vk_fsr_join();
        } else if (i != 3) {
            CHECK(submit(&v, true));
            CHECK_EQ(fake.creates - before, i == 0 || i == 2 ? 1 : 2);
            CHECK_EQ(session.pending - pending, i == 0 ? 0 : 1);
            CHECK_EQ(fake.evaluations, calls + 1);
            unsigned flags = FFX_HDR | FFX_AUTO_EXPOSURE | (i == 4 ? FFX_INVERTED : 0);
            CHECK_EQ(fake.flags, i == 6 ? flags : flags | FFX_INFINITE);
        }
        vk_view_close(&session);
        vk_fsr_collect(UINT64_MAX);
        CHECK(vk_fsr_ready() && !session.first.provider);
        CHECK_EQ(fake.creates, fake.destroys + 1);    // only the size-query probe
    }
}

static void t_fake(Cpu *cpu) {
    PFN_vkCmdPipelineBarrier2 saved = vkCmdPipelineBarrier2;
    vkCmdPipelineBarrier2 = barriers;
    barrier_calls = 0;
    char mode[64], sharp[20];
    snprintf(mode, sizeof mode, "%s", cfg_str("upscale-quality"));
    snprintf(sharp, sizeof sharp, "%lld", cfg_int("upscale-sharpness"));
    cfg_set("upscale-sharpness", "37", "FSR test");
    memset(&fake, 0, sizeof fake);
    CHECK_EQ(menu_status().state, GFX_UPSCALE_UNCHECKED);   // no probe in this back end yet
    // Each refusal reaches the menu as a class in the player's words (vk-backend.md#the-upscaler-row).
    vk_fsr_probe(load, 0);
    CHECK(strstr(vk_fsr_status(), "lacks RGBA16"));
    GfxUpscaleStatus st = menu_status();
    CHECK(st.state == GFX_UPSCALE_REFUSED && st.why == GFX_UPSCALE_WHY_GPU && !st.drawing);
    end();
    CHECK_EQ(menu_status().state, GFX_UPSCALE_UNCHECKED);
    fake.missing = 1;
    begin();
    CHECK(strstr(vk_fsr_status(), "pair missing"));
    CHECK_EQ(menu_status().why, GFX_UPSCALE_WHY_NOT_INSTALLED);
    end();
    fake.missing = 0, fake.empty = 1;
    begin();
    CHECK(strstr(vk_fsr_status(), "no upscaler"));
    CHECK_EQ(menu_status().why, GFX_UPSCALE_WHY_GPU);
    end();
    fake.empty = 0, fake.nversions = 1, fake.deny_create = 1;
    begin();
    CHECK(strstr(vk_fsr_status(), "context creation refused"));
    CHECK_EQ(menu_status().why, GFX_UPSCALE_WHY_OTHER);
    end();
    fake.deny_create = 0, fake.bad_version = 1;
    begin();
    CHECK(strstr(vk_fsr_status(), "differs"));
    end();
    fake.bad_version = 0;
    const char *modes[] = {"native", "quality", "balanced", "performance", "ultra-performance"};
    for (fake.mode = 0; fake.mode < 5; fake.mode++) {
        cfg_set("upscale-quality", modes[fake.mode], "FSR test");
        fake.nversions = fake.mode == 0 ? 1 : 3;
        begin();
        CHECK(vk_fsr_ready());
        CHECK(strstr(vk_fsr_status(), fake.mode ? "4.1.2" : "3.1.6 (AMD did not list FSR 4"));
        GfxUpscaleStatus ready = menu_status();   // the menu's version is the short one, without the explanation
        CHECK(ready.state == GFX_UPSCALE_READY && !strcmp(ready.version, fake.mode ? "FSR 4.1.2" : "FSR 3.1.6"));
        // The menu's sizes come from AMD's own query for the quality it shows, whatever quality this run uses.
        uint32_t w, h;
        unsigned asked = fake.queries, was = fake.mode;
        fake.mode = 3;   // the fake checks the mode it is asked for
        CHECK(vk_upscale()->render_size(GFX_UPSCALER_FSR, "performance", 1351, 777, &w, &h));
        CHECK(w == 1351 - 21 && h == 777 - 9);
        CHECK(vk_upscale()->render_size(GFX_UPSCALER_FSR, "performance", 1351, 777, &w, &h));
        CHECK_EQ(fake.queries, asked + 1);   // asked once: the menu draws the row every frame
        fake.mode = was;
        VkExtent2D render;
        CHECK(vk_view_fsr.render_size((VkExtent2D){1351, 777}, &render));
        check_extent(render, (VkExtent2D){1351 - fake.mode * 7, 777 - fake.mode * 3});
        fake.invalid_size = 1;
        CHECK(!vk_view_fsr.render_size((VkExtent2D){1351, 777}, &render));
        check_extent(render, (VkExtent2D){0});
        fake.invalid_size = 0;
        if (fake.mode == 0) first_camera();
        if (fake.mode == 1) cameras();
        if (fake.mode == 3) pending_retirement();
        if (fake.mode == 2) {
            ViewInput a = camera(1, (VkExtent2D){700, 400});
            fake.deny_create = 1;
            CHECK(!submit(&a, true));
            fake.deny_create = 0;
        }
        end();
    }
    CHECK_EQ(barrier_calls, 2 * fake.evaluations);
    vkCmdPipelineBarrier2 = saved;
    cfg_set("upscale-quality", mode, "FSR test");
    cfg_set("upscale-sharpness", sharp, "FSR test");
}

static void t_real(Cpu *cpu) {
    if (st_vk_skipped("gfx-vk-fsr-real")) return;
    char why[256];
    if (!vk_ctx_init(&(VkCtxOptions){.device_index = -1, .probe_fsr = 1}, why, sizeof why)) {
        rt_say("selftest: FSR device setup failed: %s", why);
        CHECK(0);
        return;
    }
    vk_view_start("fsr");
    vk_fsr_join();
    if (vk_fsr_ready()) {
        VkExtent2D render;
        CHECK(vk_view_scene_size((VkExtent2D){1920, 1080}, &render));
        rt_say("selftest: %s, 1920x1080 uses %ux%u", vk_fsr_status(), render.width, render.height);
    } else {
        rt_say("selftest: gfx-vk-fsr-real skipped: %s", vk_fsr_status());
        CHECK(strstr(vk_fsr_status(), "pair missing") || strstr(vk_fsr_status(), "no Linux") ||
              strstr(vk_fsr_status(), "no upscaler") || strstr(vk_fsr_status(), "device lacks"));
    }
    vk_view_stop();
    vk_ctx_destroy();
}
// ---- gfx-vk-fsr-storage-format: FSR 3.1.6's storage images in 32-bit float components (vk_ffx_storage.c)
static void t_storage_format(Cpu *cpu) {
    (void)cpu;
    static const VkFormat pairs[][2] = {
        {VK_FORMAT_R8_UNORM, VK_FORMAT_R32_SFLOAT},
        {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R32_SFLOAT},
        {VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R32G32_SFLOAT},
        {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32G32B32A32_SFLOAT},
        {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT},
        // already 32-bit floats, or formats FSR does not bind as storage: as they are
        {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_SFLOAT},
        {VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32_SFLOAT},
        {VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT},
        {VK_FORMAT_R32_UINT, VK_FORMAT_R32_UINT},
        {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB},
        {VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_B10G11R11_UFLOAT_PACK32},
        {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT},
        {VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED},
    };
    for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; i++) CHECK_EQ(vk_ffx_storage_wide(pairs[i][0]), pairs[i][1]);
}

const SelfTest st_vk_fsr[] = {
    {"gfx-vk-fsr", NULL, t_fake},
    {"gfx-vk-fsr-real", NULL, t_real},
    {"gfx-vk-fsr-storage-format", NULL, t_storage_format},
    {NULL, NULL, NULL},
};
