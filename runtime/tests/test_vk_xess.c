// Synthetic XeSS Vulkan call-boundary checks and an optional local device probe.
// doc: docs/dev/reference/vk-backend.md#intel-xess
#include <string.h>
#include "selftest.h"
#include "vk/vk_xess_internal.h"
#include "vk/vk_view_pass.h"
#include "base/log.h"
#include "base/cfg.h"

// Fake Intel boundary: no DLL or Vulkan driver is needed for the ABI, data and lifetime checks.
// doc: docs/dev/reference/vk-backend.md#intel-xess
static struct {
    unsigned contexts, destroyed, init_calls, executions, barriers;
    int refuse, bad_size;
    XeInit last;
    XeDispatch dispatch;
} fake;

static int extensions(uint32_t *count, const char *const **names, uint32_t *minimum) {
    static const char *const needed[] = {"base", "xe", "xe"};
    *names = needed;
    *count = 3;
    *minimum = VK_API_VERSION_1_2;
    return 0;
}
static int device(VkInstance inst, VkPhysicalDevice pd, uint32_t *count, const char *const **names) {
    uint32_t minimum;
    return extensions(count, names, &minimum);
}
static int features(VkInstance inst, VkPhysicalDevice pd, void **chain) {
    *chain = &fake;
    return 0;
}
static int version(XeVersion *v) { *v = (XeVersion){2, 0, 2}; return 0; }
static int create(VkInstance inst, VkPhysicalDevice pd, VkDevice dev, void **ctx) {
    if (fake.refuse) return fake.refuse;
    *ctx = (void *)(uintptr_t)++fake.contexts;
    return 0;
}
static int select_size(void *ctx, const VkExtent2D *out, uint32_t preset, VkExtent2D *size, VkExtent2D *lo, VkExtent2D *hi) {
    if (!ctx) return -1;
    *size = preset == XE_AA ? *out : (VkExtent2D){out->width / 2, out->height / 2};
    if (fake.bad_size) size->width++;
    *lo = *hi = *size;
    return 0;
}
static int init(void *ctx, const XeInit *info) {
    fake.init_calls++;
    fake.last = *info;
    return 0;
}
static int execute(void *ctx, VkCommandBuffer cb, const XeDispatch *info) {
    fake.executions++;
    fake.dispatch = *info;
    return fake.refuse;
}
static int destroy(void *ctx) { fake.destroyed++; return 0; }
static const XeApi api = {extensions, device, features, version, create, select_size, init, execute, destroy};

static VKAPI_ATTR void VKAPI_CALL barriers(VkCommandBuffer cb, const VkDependencyInfo *dep) {
    int entering = !(fake.barriers++ & 1);
    CHECK_EQ(dep->imageMemoryBarrierCount, 4);
    for (uint32_t i = 0; i < dep->imageMemoryBarrierCount; i++) {
        const VkImageMemoryBarrier2 *b = &dep->pImageMemoryBarriers[i];
        VkImageLayout read = i == 3 ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        CHECK_EQ(b->oldLayout, entering ? VK_IMAGE_LAYOUT_GENERAL : read);
        CHECK_EQ(b->newLayout, entering ? read : VK_IMAGE_LAYOUT_GENERAL);
    }
}

static ViewSurface surface(uintptr_t id, VkFormat fmt, VkExtent2D size) {
    return (ViewSurface){.image = (VkImage)id, .view = (VkImageView)(id + 10), .whole_image = 1,
        .aspect = fmt == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
        .format = fmt, .extent = size, .rect = {{0, 0}, size}};
}

static void configure(void) {
    vk_xess_test_api(&api);
    const char *ext[2] = {"base"};
    uint32_t n = 1;
    CHECK(vk_xess_instance(ext, &n, 2));
    CHECK(n == 2 && !strcmp(ext[1], "xe"));
    void *chain = NULL;
    n = 1;
    CHECK(vk_xess_device(ext, &n, 2, &chain));
    CHECK(n == 2 && chain == &fake);
    vk_xess_start();
    vk_xess_join();
}

// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
static void first_camera(ViewInput v) {
    for (int i = 0; i < 4; i++) {
        ViewSession session = {0};
        unsigned count = fake.contexts;
        v.depth_direction = i == 1 ? VIEW_NEAR_AT_ONE : VIEW_NEAR_AT_ZERO;
        fake.refuse = i == 2 ? -2 : 0;
        int started = vk_view_prepare(&session, &vk_view_xess, v.output.extent);
        vk_xess_join();
        CHECK(started && vk_xess_ready());
        fake.refuse = 0;
        if (i != 3) {
            if (i) {
                CHECK(!vk_view_evaluate(&session, &vk_view_xess, VK_NULL_HANDLE, &v));
                vk_xess_join();
            }
            CHECK(vk_view_evaluate(&session, &vk_view_xess, VK_NULL_HANDLE, &v));
            CHECK_EQ(session.pending, i ? 1 : 0);
            CHECK_EQ(fake.contexts - count, i == 1 ? 2 : 1);
            CHECK_EQ(fake.last.flags, XE_AUTO_EXPOSURE | (i == 1 ? XE_INVERTED : 0));
            CHECK(fake.dispatch.reset && !session.first.provider);
        }
        vk_view_close(&session);
        vk_xess_collect(UINT64_MAX);
        CHECK_EQ(fake.contexts, fake.destroyed + 1);
    }
}

static void synthetic(Cpu *cpu) {
    const char *previous = cfg_str("upscale-quality");
    PFN_vkCmdPipelineBarrier2 saved = vkCmdPipelineBarrier2;
    vkCmdPipelineBarrier2 = barriers;
    memset(&fake, 0, sizeof fake);
    cfg_set("upscale-quality", "native", "XeSS test");
    vk_xess_test_api(&api);
    const char *ext[1] = {"base"};
    uint32_t n = 1;
    CHECK(!vk_xess_instance(ext, &n, 1) && n == 1);
    vk_xess_stop();
    fake.refuse = -1;
    configure();
    GfxUpscaleStatus status;
    vk_xess_upscale_status(&status);
    CHECK(status.state == GFX_UPSCALE_REFUSED && status.why == GFX_UPSCALE_WHY_GPU);
    vk_xess_stop();
    fake.refuse = 0;
    fake.bad_size = 1;
    configure();
    CHECK(!vk_xess_ready());
    vk_xess_stop();
    fake.bad_size = 0;

    CHECK(!strcmp(vk_upscale_auto(0x10de), "dlss"));
    CHECK(!strcmp(vk_upscale_auto(0x1002), "fsr"));
    CHECK(!strcmp(vk_upscale_auto(0x8086), "xess"));
    CHECK(!strcmp(vk_upscale_auto(0), "game"));
    // FSR and XeSS are offered on any GPU whose probe of the vendor's own library succeeds (capability, not maker:
    // AGENTS.md "Every GPU"); DLSS's NGX runs on NVIDIA's driver only. vk-backend.md#the-upscaler-row
    CHECK(vk_upscale_allowed(0x10de, "xess") && !vk_upscale_allowed(0x8086, "dlss"));
    CHECK(vk_upscale_allowed(0x10de, "dlss") && vk_upscale_allowed(0x8086, "xess"));
    CHECK(vk_upscale_allowed(0x1002, "fsr") && vk_upscale_allowed(0x1002, "xess"));
    CHECK(vk_upscale_allowed(0x10de, "fsr") && vk_upscale_allowed(0x8086, "fsr"));

    const char *names[] = {"native", "quality", "balanced", "performance", "ultra-performance"};
    const unsigned modes[] = {XE_AA, XE_QUALITY, XE_BALANCED, XE_PERFORMANCE, XE_ULTRA_PERFORMANCE};
    for (unsigned i = 0; i < sizeof modes / sizeof *modes; i++) {
        cfg_set("upscale-quality", names[i], "XeSS test");
        configure();
        unsigned initial_calls = fake.init_calls;
        CHECK(vk_xess_ready() && vk_xess_quality() == modes[i]);
        VkExtent2D output = {1920, 1080}, render;
        CHECK(!vk_xess_mode_size("bad", output, &render));
        CHECK(vk_xess_render_size(output, &render) && render.width == (i ? 960 : 1920));
        ViewSession session = {0};
        ViewInput v = {.camera = 20, .cut = VIEW_CONTINUOUS, .submission = 19,
            .color = surface(1, VK_FORMAT_R16G16B16A16_SFLOAT, render),
            .depth = surface(2, VK_FORMAT_D32_SFLOAT, render),
            .motion = surface(3, VK_FORMAT_R16G16_SFLOAT, render),
            .output = surface(4, VK_FORMAT_R16G16B16A16_SFLOAT, output),
            .domain = VIEW_LINEAR, .depth_direction = VIEW_NEAR_AT_ONE, .jitter = {-.25f, .125f},
            .jitter_known = 1, .motion_convention = VIEW_CURRENT_TO_PREVIOUS, .motion_scale = {1, 1},
            .storage_output = 1, .exposure_mode = VIEW_AUTO_EXPOSURE, .pre_exposure = 1};
        CHECK(vk_view_supported(&vk_view_xess, &v));
        v.jitter[0] = .6f;
        CHECK(!vk_view_supported(&vk_view_xess, &v));
        v.jitter[0] = -.25f;
        v.motion.whole_image = 0;
        CHECK(!vk_view_supported(&vk_view_xess, &v));
        v.motion.whole_image = 1;
        CHECK(!vk_view_evaluate(&session, &vk_view_xess, VK_NULL_HANDLE, &v));
        vk_view_end_frame(&session);
        vk_xess_join();
        CHECK_EQ(session.pending, 1);
        CHECK_EQ(fake.init_calls, initial_calls + 1);
        CHECK(fake.last.quality == modes[i] && fake.last.flags == (XE_AUTO_EXPOSURE | XE_INVERTED));
        CHECK(fake.last.output.width == output.width && fake.last.output.height == output.height);
        CHECK(vk_view_evaluate(&session, &vk_view_xess, VK_NULL_HANDLE, &v));
        CHECK(fake.dispatch.reset && fake.dispatch.depth.image == v.depth.image &&
              fake.dispatch.color.image == v.color.image && fake.dispatch.motion.image == v.motion.image &&
              fake.dispatch.output.image == v.output.image && fake.dispatch.render.width == render.width);
        CHECK(fake.dispatch.jitter[0] == -.25f && fake.dispatch.jitter[1] == .125f);
        CHECK(!vk_view_evaluate(&session, &vk_view_xess, VK_NULL_HANDLE, &v));   // same camera, same frame
        vk_view_end_frame(&session);
        CHECK(vk_view_evaluate(&session, &vk_view_xess, VK_NULL_HANDLE, &v) && !fake.dispatch.reset);
        vk_view_end_frame(&session);
        v.cut = VIEW_FIRST_AFTER_CUT;
        CHECK(vk_view_evaluate(&session, &vk_view_xess, VK_NULL_HANDLE, &v) && fake.dispatch.reset);
        vk_view_end_frame(&session);
        if (i == 4) {
            fake.refuse = -2;
            CHECK(!vk_view_evaluate(&session, &vk_view_xess, VK_NULL_HANDLE, &v));
            CHECK(!vk_xess_ready());
        }
        unsigned destroyed = fake.destroyed;
        vk_view_close(&session);
        vk_xess_collect(v.submission - 1);
        CHECK_EQ(fake.destroyed, destroyed);
        vk_xess_collect(v.submission);
        CHECK_EQ(fake.destroyed, destroyed + 1);
        if (i == 3) first_camera(v);
        vk_xess_stop();
        CHECK_EQ(fake.contexts, fake.destroyed);
    }
    CHECK(fake.executions == 19 && fake.barriers == 2 * fake.executions);
    vkCmdPipelineBarrier2 = saved;
    cfg_set("upscale-quality", previous, "XeSS test");
}

static void real(Cpu *cpu) {
    if (st_vk_skipped("gfx-vk-xess-real")) return;
    char why[256];
    if (!vk_ctx_init(&(VkCtxOptions){.device_index = -1, .probe_xess = 1}, why, sizeof why)) {
        rt_say("selftest: XeSS device setup failed: %s", why);
        CHECK(0);
        return;
    }
    vk_view_start("xess");
    vk_xess_join();
    if (vk_xess_ready()) {
        const char *modes[] = {"native", "quality", "balanced", "performance", "ultra-performance"};
        for (unsigned i = 0; i < sizeof modes / sizeof *modes; i++) {
            VkExtent2D render = {0};
            CHECK(vk_xess_mode_size(modes[i], (VkExtent2D){1920, 1080}, &render));
            if (!i) CHECK(render.width == 1920 && render.height == 1080);
            rt_say("selftest: %s %s, 1920x1080 uses %ux%u", vk_xess_status(), modes[i], render.width, render.height);
        }
    } else {
        GfxUpscaleStatus status;
        vk_xess_upscale_status(&status);
        rt_say("selftest: gfx-vk-xess-real skipped: %s", vk_xess_status());
        CHECK(status.state == GFX_UPSCALE_REFUSED && status.why != GFX_UPSCALE_WHY_NONE);
    }
    vk_view_stop();
    vk_ctx_destroy();
}

const SelfTest st_vk_xess[] = {
    {"gfx-vk-xess", NULL, synthetic},
    {"gfx-vk-xess-real", NULL, real}, {NULL, NULL, NULL},
};
