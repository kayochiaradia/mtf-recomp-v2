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
static char reason[256], version[160];
static enum { OFF, PROBING, READY, REFUSED } status;
static void publish(int s) { __atomic_store_n(&status, s, __ATOMIC_RELEASE); }
int vk_fsr_ready(void) { return __atomic_load_n(&status, __ATOMIC_ACQUIRE) == READY; }
const char *vk_fsr_status(void) {
    switch (__atomic_load_n(&status, __ATOMIC_ACQUIRE)) {
    case READY: return version;
    case PROBING: return "probing FidelityFX";
    case REFUSED: return reason;
    default: return "off";
    }
}

int vk_fsr_refuse(const char *why) {
    if (vk_fsr_ready()) snprintf(reason, sizeof reason, "%s: %s", version, why);
    else snprintf(reason, sizeof reason, "%s", why);
    rt_log("fsr: %s; keeping original rendering", reason);
    publish(REFUSED);
    return 0;
}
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
    if (!count) return vk_fsr_refuse("AMD lists no upscaler for this device and driver");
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
                if (major == 3) rt_log("fsr: AMD did not list FSR 4 for this device/driver; selecting FSR 3.1");
            } else vk_fsr_refuse("AMD listed neither FSR 4 nor FSR 3.1 for this device/driver");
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
    if (ctx == &probe_context)
        snprintf(version, sizeof version, "FSR %s%s", active.name,
                 !strncmp(active.name, "3.1.", 4) ? " (AMD did not list FSR 4 for this device/driver)" : "");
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
    const char *error = open_library(&api, directory);
    if (error) { vk_fsr_refuse(error); return; }
    if (!choose()) return;
    // This small device context proves creation and services size queries before any view exists.
    VkExtent2D size = {64, 64};
    char why[FSR_ERROR_SIZE];
    if (!vk_fsr_create(&probe_context, FFX_HDR | FFX_AUTO_EXPOSURE, size, size, why)) { vk_fsr_refuse(why); return; }
    rt_log("fsr: ready, %s", version);
    publish(READY);
}

void vk_fsr_probe(FfxLoader loader, int storage_supported) {
    if (!storage_supported) { vk_fsr_refuse("device lacks RGBA16 UNORM storage-image support"); return; }
    device = (FfxDevice){g_vk.dev, g_vk.pd, vkGetDeviceProcAddr};
    open_library = loader;
    directory = cfg_str("vk-fsr-path");
    const char *name = cfg_str("vk-fsr-mode");
    static const char *const modes[] = {"native", "quality", "balanced", "performance", "ultra-performance"};
    for (mode = 0; mode < 5 && strcmp(modes[mode], name); mode++) {}
    if (mode == 5) { rt_log("fsr: unknown mode '%s', using native", name); mode = 0; }
    sharpness = (float)cfg_int("vk-fsr-sharpness") / 100.f;
    publish(PROBING);
    worker = plat_thread_start(probe, NULL, 1 << 20, "fsr-init");
    if (!worker) vk_fsr_refuse("could not start FidelityFX initialisation thread");
}
void vk_fsr_device_error(VkResult result) {
    char why[150];
    snprintf(why, sizeof why, "Vulkan rejected FSR device features (%s)", vk_result_name(result));
    vk_fsr_refuse(why);
}
void vk_fsr_start(void) {
    if (__atomic_load_n(&status, __ATOMIC_ACQUIRE) == OFF) vk_fsr_probe(vk_ffx_open, g_vk.caps.fsr_storage);
}
float vk_fsr_sharpness(void) { return sharpness; }
void vk_fsr_join(void) {
    if (worker) plat_thread_join(worker);
    worker = NULL;
    vk_fsr_join_camera();
}

int vk_fsr_render_size(VkExtent2D output, VkExtent2D *render) {
    *render = (VkExtent2D){0};
    if (!vk_fsr_ready() || !output.width || !output.height) return 0;
    VkExtent2D size = {0};
    FfxSize q = {{FFX_SIZE}, output.width, output.height, mode, &size.width, &size.height};
    uint32_t result = api.query(&probe_context.handle, &q.h);
    if (result || !size.width || !size.height || size.width > output.width || size.height > output.height ||
        (!mode && (size.width != output.width || size.height != output.height))) {
        rt_log("fsr: mode %u size unavailable for %ux%u (FidelityFX %u)", mode, output.width, output.height, result);
        return 0;
    }
    *render = size;
    return 1;
}

int vk_fsr_dispatch(FsrContext *ctx, FfxDispatch *dispatch) {
    uint32_t result = api.dispatch(&ctx->handle, &dispatch->h);
    return !result || failed("upscaler dispatch", result);
}
void vk_fsr_stop(void) {
    vk_fsr_join();
    vk_fsr_collect(UINT64_MAX);
    vk_fsr_destroy(&probe_context);
    plat_lib_close(api.loader);
    plat_lib_close(api.upscaler);
    api = (FfxLibrary){0};
    probe_context = (FsrContext){0};
    selected = 0;
    publish(OFF);
}
