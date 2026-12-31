// NGX extension discovery, asynchronous device probing and optimal render size.
#include <stdio.h>
#include <string.h>
#include "base/cfg.h"
#include "platform/plat_ngx.h"
#include "vk_dlss_internal.h"
#include "vk_neural.h"

static NgxLibrary library;
static DlssExtensions extensions;
static PlatThread *worker, *camera_worker;
static NgxParams *caps;
static int initialised, mode;
static unsigned preset;
static char reason[220];
static GfxUpscaleWhy why_class;
static enum { OFF, PREPARED, INITIALISING, READY, REFUSED } status;
// NGX's PerfQualityValue by index; upscale-quality's native is DLAA (5)
static const char *const modes[] = {"performance", "balanced", "quality", "ultra-performance", NULL, "native"};
// The probe owns NGX until READY. After that, serialise the menu's size queries with replay's API calls.
static PlatMutex api_lock = PLAT_MUTEX_INIT;
static VkExtent2D suggested;   // first menu extent, handed to exactly one worker under api_lock
static int query_locked(int quality, VkExtent2D output, VkExtent2D *render);

void vk_dlss_lock(void) { plat_mutex_lock(&api_lock); }
void vk_dlss_unlock(void) { plat_mutex_unlock(&api_lock); }

static void publish(int value) { __atomic_store_n(&status, value, __ATOMIC_RELEASE); }
static int state(void) { return __atomic_load_n(&status, __ATOMIC_ACQUIRE); }
int vk_dlss_ready(void) { return state() == READY; }
const NgxApi *vk_dlss_api(void) { return &library.api; }
int vk_dlss_mode(void) { return mode; }
unsigned vk_dlss_preset(void) { return preset; }
const char *vk_dlss_status(void) {
    switch (state()) {
    case READY: return "ready";
    case INITIALISING: return "initialising";
    case PREPARED: return "waiting for Vulkan device";
    case REFUSED: return reason;
    default: return "off";
    }
}

// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
void vk_dlss_upscale_status(GfxUpscaleStatus *out) {
    int s = state();
    *out = (GfxUpscaleStatus){.state = s == READY     ? GFX_UPSCALE_READY
                                       : s == REFUSED ? GFX_UPSCALE_REFUSED
                                       : s == OFF     ? GFX_UPSCALE_UNCHECKED
                                                      : GFX_UPSCALE_CHECKING};
    if (s == REFUSED) out->why = __atomic_load_n(&why_class, __ATOMIC_ACQUIRE);
    out->model = preset ? (char)('a' + preset - 1) : 0;
}

// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
void vk_dlss_refuse_as(GfxUpscaleWhy why, const char *text) {
    snprintf(reason, sizeof reason, "%s", text);
    __atomic_store_n(&why_class, why, __ATOMIC_RELEASE);
    rt_log("dlss: %s; keeping original rendering", reason);
    publish(REFUSED);
}
void vk_dlss_refuse(const char *text) { vk_dlss_refuse_as(GFX_UPSCALE_WHY_OTHER, text); }

void vk_dlss_error(const char *operation, NgxResult result) {
    const char *detail = result == 0xbad0000c ? "driver out of date" :
                         result == 0xbad00001 ? "unsupported GPU or feature" :
                         result == 0xbad00011 ? "feature denied" : "request refused";
    char message[180];
    snprintf(message, sizeof message, "%s: %s (NGX %#x)", operation, detail, result);
    vk_dlss_refuse_as(result == 0xbad0000c ? GFX_UPSCALE_WHY_DRIVER :
                      result == 0xbad00001 ? GFX_UPSCALE_WHY_GPU : GFX_UPSCALE_WHY_OTHER, message);
}

// doc: docs/dev/reference/vk-backend.md#ngx-abi
const DlssExtensions *vk_dlss_prepare(int eligible, NgxLoader loader, const char *path) {
    if (!eligible) { vk_dlss_refuse_as(GFX_UPSCALE_WHY_GPU, "non-NVIDIA device"); return NULL; }
    GfxUpscaleWhy kind = GFX_UPSCALE_WHY_OTHER;
    const char *why = loader(&library, path, &kind);
    if (why) { vk_dlss_refuse_as(kind, why); return NULL; }
    NgxResult r = library.api.extensions(&extensions.instances, &extensions.instance,
                                         &extensions.devices, &extensions.device);
    if (r != NGX_SUCCESS) { vk_dlss_error("extension query", r); return NULL; }
    publish(PREPARED);
    return &extensions;
}

static void prepare_first(void) {
    VkExtent2D render;
    if (suggested.width && query_locked(mode, suggested, &render)) vk_dlss_prepare_camera(render, suggested);
}

static void prepare_late(void *unused) {
    vk_dlss_lock();
    if (state() == READY) prepare_first();
    vk_dlss_unlock();
}

// A long pipeline warmup can finish after NGX. The lock pairs the size with publication of READY:
// either the probe sees the first menu extent or the replay thread starts a separate builder.
// doc: docs/dev/reference/vk-backend.md#ngx-abi
void vk_dlss_output_hint(VkExtent2D output) {
    if (!g_vk.queue || !output.width || !output.height) return;
    vk_dlss_lock();
    if (!suggested.width) {
        suggested = output;
        if (state() == READY) {
            camera_worker = plat_thread_start(prepare_late, NULL, 1 << 20, "ngx-camera");
            if (!camera_worker) rt_log("dlss: no camera worker, preparing at first use");
        }
    }
    vk_dlss_unlock();
}

// doc: docs/dev/reference/vk-backend.md#ngx-abi
static void probe(void *unused) {
    const wchar_t *paths[] = {library.directory, vk_neural_folder()};
    NgxCommon info = {.paths = paths, .count = paths[1] ? 2 : 1};
    char dir[1024];
    wchar_t data[1024];
    snprintf(dir, sizeof dir, "%s", log_path());
    char *file = strrchr(dir, '/');   // log_open joins directory and filename with '/'
    if (file) file[1] = 0;
    if (!plat_ngx_directory(file ? dir : ".", data, sizeof data / sizeof *data))
        return vk_dlss_refuse("cannot encode the run log directory for NGX");
    NgxResult r = library.api.init("d99b3737-1914-49e8-81f0-b4dc09010ef1", 0, "1", data,
                                   g_vk.inst, g_vk.pd, g_vk.dev, vkGetInstanceProcAddr, vkGetDeviceProcAddr, 0x15, &info);
    if (r != NGX_SUCCESS) return vk_dlss_error("initialisation", r);
    initialised = 1;
    r = library.api.capabilities(&caps);
    if (r != NGX_SUCCESS || !caps) return vk_dlss_error("capability parameters", r);
    int update = 0, available = 0, feature_result = 0;
    ngx_read_int(caps, "SuperSampling.NeedsUpdatedDriver", &update);
    if (update) return vk_dlss_refuse_as(GFX_UPSCALE_WHY_DRIVER, "driver out of date");
    if (!ngx_read_int(caps, "SuperSampling.Available", &available) || !available) {
        if (ngx_read_int(caps, "SuperSampling.FeatureInitResult", &feature_result)) {
            if ((unsigned)feature_result == 0xbad00001)
                return vk_dlss_refuse_as(GFX_UPSCALE_WHY_GPU, "GPU does not support NGX super sampling");
            if (feature_result && feature_result != NGX_SUCCESS)
                return vk_dlss_error("super sampling feature", (unsigned)feature_result);
        }
        return vk_dlss_refuse("super sampling unavailable (driver gave no feature failure code)");
    }
    vk_neural_probe(caps);
    vk_dlss_lock();
    prepare_first();
    if (state() != REFUSED) {
        rt_log("dlss: ready");
        publish(READY);
    }
    vk_dlss_unlock();
}

void vk_dlss_start(void) {
    if (state() != PREPARED) return;
    const char *name = cfg_str("upscale-quality");
    for (mode = 0; mode < 6; mode++)
        if (modes[mode] && !strcmp(name, modes[mode])) break;
    if (mode == 6) { rt_log("dlss: unknown upscale-quality '%s', using native (DLAA)", name); mode = 5; }
    name = !strcmp(cfg_str("upscaler"), "auto") ? "default" : cfg_str("dlss-model");
    preset = 0;
    if (strcmp(name, "default")) {
        if (*name && !name[1] && strchr("jklm", *name)) preset = (unsigned)(*name - 'a' + 1);
        else if (!strcmp(name, "e") || !strcmp(name, "f"))   // in a settings file from before 2026-12-30
            rt_log("dlss: NVIDIA retired model %s: using the driver's default", name);
        else rt_log("dlss: unknown dlss-model '%s', using the driver's default", name);
    }
    suggested = (VkExtent2D){0};
    publish(INITIALISING);
    rt_log("dlss: initialising");
    worker = plat_thread_start(probe, NULL, 1 << 20, "ngx-init");
    if (!worker) vk_dlss_refuse("could not start NGX initialisation thread");
}

void vk_dlss_join(void) {
    if (worker) plat_thread_join(worker);
    if (camera_worker) plat_thread_join(camera_worker);
    worker = camera_worker = NULL;
}

// doc: docs/dev/reference/vk-backend.md#ngx-abi
static int query_locked(int quality, VkExtent2D output, VkExtent2D *render) {
    if (!caps || !output.width || !output.height) return 0;
    void *callback = NULL;
    if (!ngx_read_pointer(caps, "DLSSOptimalSettingsCallback", &callback) || !callback) {
        vk_dlss_refuse_as(GFX_UPSCALE_WHY_DRIVER, "optimal render size callback unavailable");
        return 0;
    }
    ngx_uint(caps, "Width", output.width);
    ngx_uint(caps, "Height", output.height);
    ngx_int(caps, "PerfQualityValue", quality);
    ngx_int(caps, "RTXValue", 0);
    NgxResult r = ((NgxResult (*)(NgxParams *))callback)(caps);
    if (r != NGX_SUCCESS || !ngx_read_uint(caps, "OutWidth", &render->width) ||
        !ngx_read_uint(caps, "OutHeight", &render->height) || !render->width || !render->height ||
        render->width > output.width || render->height > output.height ||
        (quality == 5 && (render->width != output.width || render->height != output.height))) {
        rt_log("dlss: NGX offers no %s size for %ux%u (%#x)", modes[quality], output.width, output.height, r);
        *render = (VkExtent2D){0};
        return 0;
    }
    return 1;
}

static int query_size(int quality, VkExtent2D output, VkExtent2D *render) {
    *render = (VkExtent2D){0};
    vk_dlss_lock();
    int ok = state() == READY && query_locked(quality, output, render);
    vk_dlss_unlock();
    return ok;
}

int vk_dlss_render_size(VkExtent2D output, VkExtent2D *render) {
    return query_size(mode, output, render);
}

int vk_dlss_mode_size(const char *name, VkExtent2D output, VkExtent2D *render) {
    for (unsigned i = 0; i < sizeof modes / sizeof *modes; i++)
        if (modes[i] && !strcmp(modes[i], name)) return query_size((int)i, output, render);
    *render = (VkExtent2D){0};
    return 0;
}

void vk_dlss_stop(void) {
    vk_dlss_join();
    vk_dlss_collect(UINT64_MAX);   // session closed and GPU drained by the caller
    vk_dlss_lock();   // no size query from here on: it sees OFF and no parameters
    publish(OFF);
    vk_dlss_drop_camera();
    NgxParams *was = caps;
    caps = NULL;
    vk_dlss_unlock();
    vk_upscale_forget(GFX_UPSCALER_DLSS);
    if (was) library.api.dispose(was);
    if (initialised) {
        unsigned remaining = 0;
        NgxResult r = library.api.shutdown(g_vk.dev, &remaining);
        if (r != NGX_SUCCESS || remaining) rt_log("dlss: shutdown result %#x, remaining references %u", r, remaining);
    }
    if (library.library) plat_lib_close(library.library);
    library = (NgxLibrary){0};
    extensions = (DlssExtensions){0};
    initialised = 0;
    __atomic_store_n(&why_class, GFX_UPSCALE_WHY_NONE, __ATOMIC_RELEASE);
}
