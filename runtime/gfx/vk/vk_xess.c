// Optional XeSS-SR. Ask Intel's runtime for this device's Vulkan requirements and supported input sizes.
// doc: docs/dev/reference/vk-backend.md#intel-xess
#include <stdio.h>
#include <string.h>
#include "base/cfg.h"
#include "vk_vendor_lib.h"
#include "vk_xess_internal.h"

static XeApi api;
static void *library, *probe;
static PlatThread *worker;
static PlatMutex size_lock = PLAT_MUTEX_INIT;
enum { OFF, FOUND, CONFIGURED, PROBING, READY, REFUSED };
static int state;
static GfxUpscaleWhy reason;
static char status[192], version[64];
static unsigned mode;
static const struct {
    const char *name;
    unsigned quality;
} qualities[] = {
    {"native", XE_AA}, {"quality", XE_QUALITY}, {"balanced", XE_BALANCED},
    {"performance", XE_PERFORMANCE}, {"ultra-performance", XE_ULTRA_PERFORMANCE},
};

static int phase(void) { return __atomic_load_n(&state, __ATOMIC_ACQUIRE); }
static void publish(int value) { __atomic_store_n(&state, value, __ATOMIC_RELEASE); }
const XeApi *vk_xess_api(void) { return &api; }
int vk_xess_ready(void) { return phase() == READY; }
unsigned vk_xess_quality(void) { return mode; }

const char *vk_xess_status(void) {
    int s = phase();
    return s == REFUSED ? status : s == READY ? version : s == OFF ? "off" : "checking XeSS";
}

void vk_xess_upscale_status(GfxUpscaleStatus *out) {
    int s = phase();
    *out = (GfxUpscaleStatus){.state = s == READY ? GFX_UPSCALE_READY : s == REFUSED ? GFX_UPSCALE_REFUSED :
                                      s == OFF ? GFX_UPSCALE_UNCHECKED : GFX_UPSCALE_CHECKING};
    if (s == REFUSED) out->why = __atomic_load_n(&reason, __ATOMIC_ACQUIRE);
    if (s == READY) snprintf(out->version, sizeof out->version, "%s", version);
}

int vk_xess_refuse(GfxUpscaleWhy why, const char *text) {
    snprintf(status, sizeof status, "%s", text);
    __atomic_store_n(&reason, why, __ATOMIC_RELEASE);
    rt_log("xess: %s; keeping original rendering", status);
    publish(REFUSED);
    return 0;
}

int vk_xess_error(const char *operation, int code) {
    char message[160];
    snprintf(message, sizeof message, "%s failed (XeSS %d)", operation, code);
    GfxUpscaleWhy why = code == -1 || code == -10 ? GFX_UPSCALE_WHY_GPU : code == -2 ? GFX_UPSCALE_WHY_DRIVER :
                         code == -11 ? GFX_UPSCALE_WHY_FILES : GFX_UPSCALE_WHY_OTHER;
    return vk_xess_refuse(why, message);
}

void vk_xess_test_api(const XeApi *test) {
    api = *test;
    publish(FOUND);
}

int vk_xess_prepare(void) {
    if (phase() != OFF) return phase() == FOUND;
#ifdef _WIN32
    const char *directory = cfg_str("vk-xess-path");
    char path[2300];
    if (strcmp(directory, "auto")) {
        if (!plat_path_absolute(directory) || !vk_vendor_path(path, sizeof path, directory, "libxess.dll"))
            return vk_xess_refuse(GFX_UPSCALE_WHY_FILES, "vk-xess-path needs an absolute directory with libxess.dll");
    } else if (!vk_vendor_find(path, sizeof path, "libxess.dll", NULL))
        return vk_xess_refuse(GFX_UPSCALE_WHY_NOT_INSTALLED, "libxess.dll missing (install XeSS or set vk-xess-path)");
    library = plat_lib_open_local(path);
    if (!library) return vk_xess_refuse(GFX_UPSCALE_WHY_FILES, "could not load libxess.dll");
#define XE(field, name) \
    if (!(api.field = (__typeof__(api.field))plat_lib_sym(library, name))) \
        return vk_xess_refuse(GFX_UPSCALE_WHY_FILES, "libxess.dll lacks " name)
    XE(instance, "xessVKGetRequiredInstanceExtensions");
    XE(device, "xessVKGetRequiredDeviceExtensions");
    XE(features, "xessVKGetRequiredDeviceFeatures");
    XE(version, "xessGetVersion");
    XE(create, "xessVKCreateContext");
    XE(size, "xessGetOptimalInputResolution");
    XE(init, "xessVKInit");
    XE(execute, "xessVKExecute");
    XE(destroy, "xessDestroyContext");
#undef XE
    publish(FOUND);
    return 1;
#else
    return vk_xess_refuse(GFX_UPSCALE_WHY_SYSTEM, "the pinned Intel runtime is for Windows x64");
#endif
}

static int append(const char **ext, uint32_t *n, uint32_t limit, const char *const *more, uint32_t count) {
    // The caller limits unique names. A requirement already enabled, or repeated by the SDK, uses no slot.
    if (*n > limit || count > 1024 || (count && !more)) return 0;
    for (uint32_t i = 0; i < count; i++) {
        if (!more[i] || !*more[i]) return 0;
        uint32_t j = 0;
        while (j < *n && strcmp(more[i], ext[j])) j++;
        if (j != *n) continue;
        if (*n >= limit) return 0;
        ext[(*n)++] = more[i];
    }
    return 1;
}

int vk_xess_instance(const char **ext, uint32_t *n, uint32_t limit) {
    if (phase() != FOUND) return 0;
    uint32_t count = 0, minimum = 0, total = *n;
    const char *const *names = NULL;
    int code = api.instance(&count, &names, &minimum);
    if (code < 0) return vk_xess_error("instance requirements", code);
    if (minimum > VK_API_VERSION_1_3 || !append(ext, &total, limit, names, count))
        return vk_xess_refuse(GFX_UPSCALE_WHY_DRIVER, "unsupported XeSS Vulkan instance requirements");
    *n = total;
    return 1;
}

// The SDK may insert its own nodes into the chain. A failed attempt must rebuild the original feature list.
int vk_xess_device(const char **ext, uint32_t *n, uint32_t limit, void **features) {
    if (phase() != FOUND) return 0;
    uint32_t count = 0, total = *n;
    const char *const *names = NULL;
    int code = api.device(g_vk.inst, g_vk.pd, &count, &names);
    if (code < 0) return vk_xess_error("device extensions", code);
    if (!append(ext, &total, limit, names, count))
        return vk_xess_refuse(GFX_UPSCALE_WHY_DRIVER, "invalid XeSS device extension list");
    code = api.features(g_vk.inst, g_vk.pd, features);
    if (code < 0) return vk_xess_error("device features", code);
    *n = total;
    publish(CONFIGURED);
    return 1;
}

static unsigned quality(const char *name) {
    for (size_t i = 0; i < sizeof qualities / sizeof *qualities; i++)
        if (!strcmp(name, qualities[i].name)) return qualities[i].quality;
    return 0;
}

static int query(unsigned preset, VkExtent2D output, VkExtent2D *render) {
    *render = (VkExtent2D){0};
    if (!preset || !output.width || !output.height) return 0;
    VkExtent2D minimum, maximum, size = {0};
    int code = api.size(probe, &output, preset, &size, &minimum, &maximum);
    if (code < 0 || !size.width || !size.height || size.width > output.width || size.height > output.height ||
        (preset == XE_AA && (size.width != output.width || size.height != output.height))) return 0;
    *render = size;
    return 1;
}

static int render_size(unsigned preset, VkExtent2D output, VkExtent2D *render) {
    plat_mutex_lock(&size_lock);
    int ok = vk_xess_ready() && query(preset, output, render);
    plat_mutex_unlock(&size_lock);
    return ok;
}

int vk_xess_render_size(VkExtent2D output, VkExtent2D *render) { return render_size(mode, output, render); }
int vk_xess_mode_size(const char *name, VkExtent2D output, VkExtent2D *render) {
    return render_size(quality(name), output, render);
}

static void check(void *unused) {
    (void)unused;
    XeVersion sdk = {0};
    int code = api.version(&sdk);
    if (code < 0) { vk_xess_error("version query", code); return; }
    code = api.create(g_vk.inst, g_vk.pd, g_vk.dev, &probe);
    if (code < 0 || !probe) { vk_xess_error("Vulkan context creation", code); return; }
    if (code) rt_log("xess: context creation warning %d", code);
    VkExtent2D test;
    if (!query(mode, (VkExtent2D){1920, 1080}, &test)) {
        vk_xess_refuse(GFX_UPSCALE_WHY_GPU, "no valid Intel input resolution for the requested mode");
        return;
    }
    snprintf(version, sizeof version, "XeSS %u.%u.%u", sdk.major, sdk.minor, sdk.patch);
    rt_log("xess: %s ready, %ux%u -> 1920x1080", version, test.width, test.height);
    publish(READY);
}

void vk_xess_start(void) {
    if (phase() != CONFIGURED) return;
    const char *name = cfg_str("upscale-quality");
    mode = quality(name);
    if (!mode) {
        rt_log("xess: unknown upscale-quality '%s', using native (XeSS Native AA)", name);
        mode = XE_AA;
    }
    publish(PROBING);
    worker = plat_thread_start(check, NULL, 2 << 20, "xess-init");
    if (!worker) vk_xess_refuse(GFX_UPSCALE_WHY_OTHER, "could not start XeSS initialisation thread");
}

void vk_xess_join(void) {
    if (worker) plat_thread_join(worker);
    worker = NULL;
    vk_xess_join_camera();
}

void vk_xess_stop(void) {
    vk_xess_join();
    vk_xess_collect(UINT64_MAX);
    plat_mutex_lock(&size_lock);
    publish(OFF);
    if (probe) api.destroy(probe);
    probe = NULL;
    plat_lib_close(library);
    library = NULL;
    api = (XeApi){0};
    plat_mutex_unlock(&size_lock);
    vk_upscale_forget(GFX_UPSCALER_XESS);
}
