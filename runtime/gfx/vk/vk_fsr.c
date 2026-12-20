// Probe the device once on a worker. The API's enumerated IDs are opaque and specific to this device.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "base/cfg.h"
#include "vk_fsr_internal.h"

static FfxLibrary api;
static FfxLoader open_library;
static PlatThread *worker;
static FsrContext probe_context;
static FfxDevice device;
static uint64_t selected;
static unsigned mode;
static float sharpness;
static const char *directory;
static char reason[256], version[160], short_version[64];
static GfxUpscaleWhy why_class;
static enum { OFF, PROBING, READY, REFUSED } status;
// The probe context's size queries (the menu's thread, a camera's) and its teardown.
static PlatMutex size_lock = PLAT_MUTEX_INIT;
static const char *const modes[] = {"native", "quality", "balanced", "performance", "ultra-performance"};
static void publish(int s) { __atomic_store_n(&status, s, __ATOMIC_RELEASE); }
int vk_fsr_ready(void) { return __atomic_load_n(&status, __ATOMIC_ACQUIRE) == READY; }
// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
void vk_fsr_upscale_status(GfxUpscaleStatus *out) {
    int s = __atomic_load_n(&status, __ATOMIC_ACQUIRE);
    *out = (GfxUpscaleStatus){.state = s == READY     ? GFX_UPSCALE_READY
                                       : s == REFUSED ? GFX_UPSCALE_REFUSED
                                       : s == OFF     ? GFX_UPSCALE_UNCHECKED
                                                      : GFX_UPSCALE_CHECKING};
    if (s == REFUSED) out->why = __atomic_load_n(&why_class, __ATOMIC_ACQUIRE);
    if (s == READY || s == REFUSED)   // written by the probe before it published either
        snprintf(out->version, sizeof out->version, "%s", short_version);
}
const char *vk_fsr_status(void) {
    switch (__atomic_load_n(&status, __ATOMIC_ACQUIRE)) {
    case READY: return version;
    case PROBING: return "probing FidelityFX";
    case REFUSED: return reason;
    default: return "off";
    }
}

// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
int vk_fsr_refuse_as(GfxUpscaleWhy why, const char *text) {
    if (vk_fsr_ready()) snprintf(reason, sizeof reason, "%s: %s", version, text);
    else snprintf(reason, sizeof reason, "%s", text);
    __atomic_store_n(&why_class, why, __ATOMIC_RELEASE);
    rt_log("fsr: %s; keeping original rendering", reason);
    publish(REFUSED);
    return 0;
}
int vk_fsr_refuse(const char *text) { return vk_fsr_refuse_as(GFX_UPSCALE_WHY_OTHER, text); }
static int failed(const char *operation, uint32_t code) {
    char message[250];
    snprintf(message, sizeof message, "%s refused (FidelityFX %u)", operation, code);
    return vk_fsr_refuse(message);
}

// doc: docs/dev/reference/vk-backend.md#fidelityfx-vulkan
static int choose(void) {
    uint64_t count = 0;
    FfxVersions q = {{FFX_VERSIONS}, FFX_UPSCALE, &device, &count};
    uint32_t result = api.query(NULL, &q.h);
    if (result) return failed("device version count", result);
    if (!count) return vk_fsr_refuse_as(GFX_UPSCALE_WHY_GPU, "AMD lists no upscaler for this device and driver");
    uint64_t capacity = count;
    if (capacity > SIZE_MAX / sizeof(uint64_t)) return vk_fsr_refuse("invalid AMD provider count");
    uint64_t *ids = calloc(capacity, sizeof *ids);
    const char **names = calloc(capacity, sizeof *names);
    int ok = 0;
    if (!ids || !names) {
        vk_fsr_refuse("out of memory reading AMD provider list");
    } else {
        q.ids = ids, q.names = names;
        result = api.query(NULL, &q.h);
        if (result) failed("device version list", result);
        else if (count > capacity) vk_fsr_refuse("AMD provider count changed during enumeration");
        else {
            unsigned major = 0, minor = 0, patch = 0;
            for (uint64_t i = 0; i < count; i++) {
                unsigned a, b, c;
                rt_log("fsr: AMD offers %s on %s", names[i] ? names[i] : "(unnamed)", g_vk.props.deviceName);
                if (!names[i] || !ids[i] || sscanf(names[i], "%u.%u.%u", &a, &b, &c) != 3) continue;
                if (a != 4 && !(a == 3 && b == 1)) continue;
                if (a < major || (a == major && (b < minor || (b == minor && c <= patch)))) continue;
                major = a, minor = b, patch = c, selected = ids[i];
            }
            if (selected) {
                ok = 1;
                if (major == 3 && minor == 1 && patch == 6 && open_library == vk_ffx_open) {
                    if (vk_ffx_storage_supported()) device.get_proc = vk_ffx_storage_proc;
                    else ok = vk_fsr_refuse_as(GFX_UPSCALE_WHY_GPU, "FSR 3.1.6 requires filterable FP32 storage");
                }
                if (major == 3) rt_log("fsr: AMD did not list FSR 4 for this device/driver; selecting FSR 3.1");
            } else vk_fsr_refuse_as(GFX_UPSCALE_WHY_GPU, "AMD listed neither FSR 4 nor FSR 3.1 for this device/driver");
        }
    }
    free(names);
    free(ids);
    return ok;
}

// doc: docs/dev/reference/vk-backend.md#fidelityfx-vulkan
int vk_fsr_create(FsrContext *ctx, unsigned flags, VkExtent2D render, VkExtent2D output, char error[FSR_ERROR_SIZE]) {
    ctx->backend = (FfxBackend){{FFX_BACKEND}, device};
    ctx->override = (FfxOverride){{FFX_OVERRIDE, &ctx->backend.h}, selected};
    ctx->version = (FfxVersion){{FFX_API_VERSION, &ctx->override.h}, FFX_SDK};
    ctx->create = (FfxCreate){{FFX_UPSCALE, &ctx->version.h}, flags, render, output};
    uint32_t result = api.create(&ctx->handle, &ctx->create.h, NULL);
    if (result || !ctx->handle) {
        snprintf(error, FSR_ERROR_SIZE, "upscaler context creation refused (FidelityFX %u)", result);
        return 0;
    }
    FfxProvider active = {{FFX_PROVIDER}};
    result = api.query(&ctx->handle, &active.h);
    if (result) {
        snprintf(error, FSR_ERROR_SIZE, "active provider query refused (FidelityFX %u)", result);
        return 0;
    }
    if (active.id != selected || !active.name) {
        snprintf(error, FSR_ERROR_SIZE, "active provider differs from the selected AMD version");
        return 0;
    }
    if (ctx == &probe_context) {
        snprintf(version, sizeof version, "FSR %s%s", active.name,
                 !strncmp(active.name, "3.1.", 4) ? " (AMD did not list FSR 4 for this device/driver)" : "");
        snprintf(short_version, sizeof short_version, "FSR %s", active.name);
    }
    return 1;
}

void vk_fsr_destroy(FsrContext *ctx) {
    if (ctx->handle) {
        uint32_t result = api.destroy(&ctx->handle, NULL);
        if (result) rt_log("fsr: destroy context refused (FidelityFX %u)", result);
    }
}

static void probe(void *unused) {
    (void)unused;
    GfxUpscaleWhy kind = GFX_UPSCALE_WHY_OTHER;
    const char *error = open_library(&api, directory, &kind);
    if (error) { vk_fsr_refuse_as(kind, error); return; }
    if (!choose()) return;
    // This small device context proves creation and services size queries before any view exists.
    VkExtent2D size = {64, 64};
    char why[FSR_ERROR_SIZE];
    if (!vk_fsr_create(&probe_context, FFX_HDR | FFX_AUTO_EXPOSURE, size, size, why)) { vk_fsr_refuse(why); return; }
    rt_log("fsr: ready, %s", version);
    publish(READY);
}

void vk_fsr_probe(FfxLoader loader, int storage_supported) {
    if (!storage_supported) {
        vk_fsr_refuse_as(GFX_UPSCALE_WHY_GPU, "device lacks RGBA16 UNORM storage-image support");
        return;
    }
    device = (FfxDevice){g_vk.dev, g_vk.pd, vkGetDeviceProcAddr};
    open_library = loader;
    directory = cfg_str("vk-fsr-path");
    const char *name = cfg_str("upscale-quality");
    for (mode = 0; mode < 5 && strcmp(modes[mode], name); mode++) {}
    if (mode == 5) { rt_log("fsr: unknown upscale-quality '%s', using native (Native AA)", name); mode = 0; }
    sharpness = !strcmp(cfg_str("upscaler"), "auto") ? 0.f : (float)cfg_int("upscale-sharpness") / 100.f;
    publish(PROBING);
    worker = plat_thread_start(probe, NULL, 1 << 20, "fsr-init");
    if (!worker) vk_fsr_refuse("could not start FidelityFX initialisation thread");
}
void vk_fsr_device_error(VkResult result) {
    char why[150];
    snprintf(why, sizeof why, "Vulkan rejected FSR device features (%s)", vk_result_name(result));
    vk_fsr_refuse_as(GFX_UPSCALE_WHY_DRIVER, why);
}
void vk_fsr_start(void) {
    if (__atomic_load_n(&status, __ATOMIC_ACQUIRE) == OFF) vk_fsr_probe(vk_ffx_open, g_vk.caps.fsr_storage);
}
VkFormat vk_fsr_output_format(void) {
    return device.get_proc == vk_ffx_storage_proc ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT;
}
float vk_fsr_sharpness(void) { return sharpness; }
void vk_fsr_join(void) {
    if (worker) plat_thread_join(worker);
    worker = NULL;
    vk_fsr_join_camera();
}

static int query_size(unsigned m, VkExtent2D output, VkExtent2D *render) {
    *render = (VkExtent2D){0};
    if (!output.width || !output.height) return 0;
    plat_mutex_lock(&size_lock);
    VkExtent2D size = {0};
    uint32_t result = 1;
    int asked = vk_fsr_ready() && probe_context.handle;
    if (asked) {
        FfxSize q = {{FFX_SIZE}, output.width, output.height, m, &size.width, &size.height};
        result = api.query(&probe_context.handle, &q.h);
    }
    plat_mutex_unlock(&size_lock);
    if (!asked) return 0;
    if (result || !size.width || !size.height || size.width > output.width || size.height > output.height ||
        (!m && (size.width != output.width || size.height != output.height))) {
        rt_log("fsr: %s size unavailable for %ux%u (FidelityFX %u)", modes[m], output.width, output.height, result);
        return 0;
    }
    *render = size;
    return 1;
}

int vk_fsr_render_size(VkExtent2D output, VkExtent2D *render) { return query_size(mode, output, render); }

int vk_fsr_mode_size(const char *quality, VkExtent2D output, VkExtent2D *render) {
    for (unsigned m = 0; m < 5; m++)
        if (!strcmp(modes[m], quality)) return query_size(m, output, render);
    *render = (VkExtent2D){0};
    return 0;
}

int vk_fsr_dispatch(FsrContext *ctx, FfxDispatch *dispatch) {
    uint32_t result = api.dispatch(&ctx->handle, &dispatch->h);
    return !result || failed("upscaler dispatch", result);
}
void vk_fsr_stop(void) {
    vk_fsr_join();
    vk_fsr_collect(UINT64_MAX);
    plat_mutex_lock(&size_lock);   // no size query from here on: it sees OFF
    publish(OFF);
    vk_fsr_destroy(&probe_context);
    plat_lib_close(api.loader);
    plat_lib_close(api.upscaler);
    api = (FfxLibrary){0};
    probe_context = (FsrContext){0};
    plat_mutex_unlock(&size_lock);
    vk_upscale_forget(GFX_UPSCALER_FSR);
    selected = 0;
    short_version[0] = 0;
    __atomic_store_n(&why_class, GFX_UPSCALE_WHY_NONE, __ATOMIC_RELEASE);
}
