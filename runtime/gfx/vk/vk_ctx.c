// The Vulkan instance and device: which GPU (automatic, or vk-device), the capability table's verdict on it, the
// Khronos validation layer when asked for. doc: docs/dev/reference/vk-backend.md#device
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "vk_int.h"
#include "vk_dlss.h"
#include "vk_fsr.h"
#include "vk_xess.h"

VkCtx g_vk;

// The vendor's binary of a lost GPU next to the log: <log>-gpu-fault.bin (NVIDIA: an Aftermath crash dump after a
// 56-byte header; vk-backend.md#a-lost-gpu says how to read it).
static void save_binary(const void *bin, uint64_t size) {
    char path[1300];
    snprintf(path, sizeof path, "%s", log_path());
    char *dot = strrchr(path, '.');
    if (dot) *dot = 0;
    strcat(path, "-gpu-fault.bin");
    FILE *f = fopen(path, "wb");
    size_t put = f ? fwrite(bin, 1, (size_t)size, f) : 0;
    if (f) fclose(f);
    rt_log("vk: the driver's binary fault dump (%llu bytes): %s", (unsigned long long)size,
           put == size ? path : "could not be written");
}

// The driver's report of a lost GPU (VK_EXT_device_fault): the addresses it names and their kind, its fault codes.
// doc: docs/dev/reference/vk-backend.md#a-lost-gpu
static void fault_report(void) {
    if (!g_vk.caps.device_fault || !vkGetDeviceFaultInfoEXT || !g_vk.dev) return;
    VkDeviceFaultCountsEXT n = {VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
    if (vkGetDeviceFaultInfoEXT(g_vk.dev, &n, NULL) != VK_SUCCESS) return;
    VkDeviceFaultAddressInfoEXT addr[16];
    VkDeviceFaultVendorInfoEXT vend[16];
    n.addressInfoCount = n.addressInfoCount < 16 ? n.addressInfoCount : 16;
    n.vendorInfoCount = n.vendorInfoCount < 16 ? n.vendorInfoCount : 16;
    void *bin = g_vk.caps.fault_binary && n.vendorBinarySize ? malloc(n.vendorBinarySize) : NULL;
    if (!bin) n.vendorBinarySize = 0;
    VkDeviceFaultInfoEXT fi = {VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT, NULL, "", addr, vend, bin};
    VkResult r = vkGetDeviceFaultInfoEXT(g_vk.dev, &n, &fi);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return;
    static const char *const KIND[] = {"none", "read (invalid)", "write (invalid)", "execute (invalid)",
                                       "instruction pointer (unknown)", "instruction pointer (invalid)",
                                       "instruction pointer (fault)"};
    rt_log("vk: the driver's fault report: %s; %u addresses, %u vendor entries", fi.description, n.addressInfoCount,
           n.vendorInfoCount);
    for (uint32_t i = 0; i < n.addressInfoCount; i++)
        rt_log("vk: fault address %#llx (+-%#llx): %s", (unsigned long long)addr[i].reportedAddress,
               (unsigned long long)addr[i].addressPrecision, addr[i].addressType < 7 ? KIND[addr[i].addressType] : "?");
    for (uint32_t i = 0; i < n.vendorInfoCount; i++)
        rt_log("vk: vendor fault: %s (code %#llx, data %#llx)", vend[i].description,
               (unsigned long long)vend[i].vendorFaultCode, (unsigned long long)vend[i].vendorFaultData);
    if (bin) save_binary(bin, n.vendorBinarySize);
    free(bin);
    char path[1300];   // the machine code the driver made, in its cache format (vk-backend.md#a-lost-gpu)
    snprintf(path, sizeof path, "%s", log_path());
    char *dot = strrchr(path, '.');
    if (dot) *dot = 0;
    strcat(path, "-pipelines.bin");
    vk_pipe_cache_save_to(path);
}

void vk_die(VkResult r, const char *what, const char *file, int line) {
    // AMD's Windows driver answers UNKNOWN once it reset a hung GPU (mkw-recomp c5c2fce4).
    if (r == VK_ERROR_UNKNOWN) rt_log("vk: %s failed with VK_ERROR_UNKNOWN: treated as a lost GPU", what);
    if (r == VK_ERROR_DEVICE_LOST || r == VK_ERROR_UNKNOWN) {
        fault_report();
        rt_fatal("vk: the GPU was lost (%s: %s at %s:%d): the driver reset the device; the log above has the last "
                 "submissions. Restart the PC: a driver can keep failing after a reset until then. If it repeats, update "
                 "the GPU driver, run with --vk-validation 1 and report the log", what, vk_result_name(r), file, line);
    }
    rt_fatal("vk: %s failed with %s (%d) at %s:%d", what, vk_result_name(r), (int)r, file, line);
}

void vk_name(VkObjectType t, uint64_t h, const char *fmt, ...) {
    if (!vkSetDebugUtilsObjectNameEXT || !g_vk.caps.debug_utils || !h) return;
    char name[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(name, sizeof name, fmt, ap);
    va_end(ap);
    VkDebugUtilsObjectNameInfoEXT ni = {VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, NULL, t, h, name};
    vkSetDebugUtilsObjectNameEXT(g_vk.dev, &ni);
}

static uint64_t g_validation_total;   // every message of the process (g_vk's count is the device's)
uint64_t vk_backend_validation_count(void) { return __atomic_load_n(&g_validation_total, __ATOMIC_RELAXED); }

// The validation layer's messages: errors and warnings counted and logged (the first 400 of them in full).
static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev,
                                                 VkDebugUtilsMessageTypeFlagsEXT type,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type, (void)user;
    if (!(sev & (VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)))
        return VK_FALSE;
    uint64_t n = __atomic_add_fetch(&g_vk.validation_messages, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_validation_total, 1, __ATOMIC_RELAXED);
    if (n <= 400)
        rt_log("vk validation %s: %s: %s", sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning",
               d->pMessageIdName ? d->pMessageIdName : "?", d->pMessage ? d->pMessage : "");
    return VK_FALSE;
}

static int has_layer(const char *name) {
    uint32_t n = 0;
    vkEnumerateInstanceLayerProperties(&n, NULL);
    VkLayerProperties *l = calloc(n ? n : 1, sizeof *l);
    vkEnumerateInstanceLayerProperties(&n, l);
    int found = 0;
    for (uint32_t i = 0; i < n; i++) found |= !strcmp(l[i].layerName, name);
    free(l);
    return found;
}

static int has_extension(VkPhysicalDevice pd, const char *name) {
    uint32_t n = 0;
    VkResult r = pd ? vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL) :
                      vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
    if (r != VK_SUCCESS || !n) return 0;
    VkExtensionProperties *e = calloc(n, sizeof *e);
    if (!e) return 0;
    r = pd ? vkEnumerateDeviceExtensionProperties(pd, NULL, &n, e) : vkEnumerateInstanceExtensionProperties(NULL, &n, e);
    int found = 0;
    for (uint32_t i = 0; r == VK_SUCCESS && i < n; i++) found |= !strcmp(e[i].extensionName, name);
    free(e);
    return found;
}

enum { EXT_LIMIT = 64 };

static int add_extensions(const char **ext, uint32_t *count, const char **extra, unsigned n, VkPhysicalDevice pd) {
    uint32_t base = *count;
    for (unsigned i = 0; i < n; i++) {
        unsigned j = 0;
        while (j < *count && strcmp(extra[i], ext[j])) j++;
        if (j < *count) continue;
        if (*count == EXT_LIMIT || !has_extension(pd, extra[i])) {
            char why[400];
            snprintf(why, sizeof why, "cannot enable NGX %s extension %s", pd ? "device" : "instance", extra[i]);
            vk_dlss_refuse_as(GFX_UPSCALE_WHY_DRIVER, why);
            *count = base;
            return 0;
        }
        ext[(*count)++] = extra[i];
    }
    return 1;
}

// An overlay's or recorder's broken layer can make vkCreateInstance fail: tried once more without any layer, the
// environment put back. doc: docs/dev/reference/vk-backend.md#device
static VkResult instance_without_layers(const VkInstanceCreateInfo *ci, VkResult first) {
    static const char DISABLE[] = "VK_LOADER_LAYERS_DISABLE";
    char before[512] = "";
    const char *set = getenv(DISABLE);
    if (set) snprintf(before, sizeof before, "%s", set);
    rt_log("vk: vkCreateInstance failed (%s); the layers on this PC:", vk_result_name(first));
    uint32_t n = 0;
    vkEnumerateInstanceLayerProperties(&n, NULL);
    VkLayerProperties *l = calloc(n ? n : 1, sizeof *l);
    if (l && vkEnumerateInstanceLayerProperties(&n, l) >= 0)
        for (uint32_t i = 0; i < n; i++) rt_log("vk:   %s (%s)", l[i].layerName, l[i].description);
    free(l);
    if (!plat_env_set(DISABLE, "~all~")) return first;
    VkResult r = vkCreateInstance(ci, NULL, &g_vk.inst);
    plat_env_set(DISABLE, set ? before : NULL);
    if (r == VK_SUCCESS) rt_say("vk: Vulkan started only without other programs' layers (overlays, recorders): the log lists them");
    return r;
}

static int make_instance(const VkCtxOptions *o, const DlssExtensions *ngx, char *why, unsigned cap) {
    uint32_t api = 0;
    vkEnumerateInstanceVersion(&api);
    if (api < VK_API_VERSION_1_3) {
        snprintf(why, cap, "the Vulkan loader is %u.%u; 1.3 is needed (update the GPU driver)", VK_API_VERSION_MAJOR(api),
                 VK_API_VERSION_MINOR(api));
        return 0;
    }
    const char *ext[EXT_LIMIT], *layers[1];
    uint32_t next = 0, nlay = 0;
    if (o->window) {
        if (has_extension(NULL, VK_KHR_SURFACE_EXTENSION_NAME) && has_extension(NULL, plat_window_vk_extension())) {
            ext[next++] = VK_KHR_SURFACE_EXTENSION_NAME;
            ext[next++] = plat_window_vk_extension();
            g_vk.surface_caps2 = has_extension(NULL, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
            if (g_vk.surface_caps2) ext[next++] = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
            g_vk.windowed = 1;
        } else {
            rt_say("vk: the Vulkan loader has no %s: off-screen only", plat_window_vk_extension());
        }
    }
    int debug = has_extension(NULL, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if (debug) ext[next++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    if (o->validation) {
        if (has_layer("VK_LAYER_KHRONOS_validation")) layers[nlay++] = "VK_LAYER_KHRONOS_validation";
        else rt_say("vk: --vk-validation: the Khronos validation layer is not installed (Vulkan SDK): running without");
    }
    if (ngx && !add_extensions(ext, &next, ngx->instance, ngx->instances, NULL)) return 0;
    int intel = o->probe_xess && vk_xess_instance(ext, &next, EXT_LIMIT);
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "mtf-recomp", 1, "mtf-recomp", 1,
                            VK_API_VERSION_1_3};
    VkDebugUtilsMessengerCreateInfoEXT mi = {
        VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, NULL, 0,
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
        on_message, NULL};
    VkInstanceCreateInfo ci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nlay && debug ? &mi : NULL, 0, &ai, nlay, layers,
                               next, ext};
    VkResult r = vkCreateInstance(&ci, NULL, &g_vk.inst);
    if (r != VK_SUCCESS && intel) {
        vk_xess_refuse(GFX_UPSCALE_WHY_DRIVER, "Vulkan refused XeSS instance extensions");
        g_vk.inst = VK_NULL_HANDLE;
        return make_instance(o, ngx, why, cap);
    }
    if (r != VK_SUCCESS && !nlay && r != VK_ERROR_OUT_OF_HOST_MEMORY) r = instance_without_layers(&ci, r);
    if (r != VK_SUCCESS) {
        snprintf(why, cap, "vkCreateInstance failed: %s", vk_result_name(r));
        return 0;
    }
    if (!vk_load_instance(g_vk.inst, why, cap)) return 0;
    g_vk.caps.validation = nlay > 0;
    g_vk.caps.debug_utils = debug;
    if (nlay && debug && vkCreateDebugUtilsMessengerEXT)
        vkCreateDebugUtilsMessengerEXT(g_vk.inst, &mi, NULL, &g_vk.messenger);
    return 1;
}

static const char *type_name(VkPhysicalDeviceType t) {
    switch (t) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated (shared memory)";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return "software (CPU)";
    default: return "other";
    }
}

static int rank(VkPhysicalDeviceType t) {   // automatic choice: discrete, then integrated, virtual, software
    return t == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 4 : t == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3
         : t == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 2 : t == VK_PHYSICAL_DEVICE_TYPE_CPU ? 1 : 0;
}

static uint32_t list(VkPhysicalDevice *pd, uint32_t cap) {
    uint32_t n = cap;
    if (vkEnumeratePhysicalDevices(g_vk.inst, &n, pd) < 0) return 0;
    return n;
}

int vk_ctx_list_devices(void) {
    VkPhysicalDevice pd[16];
    uint32_t n = list(pd, 16);
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        VkCaps c;
        char why[256] = "";
        int ok = vk_caps_probe(pd[i], &c, why, sizeof why);
        rt_say("vk: device %u: %s, %s, Vulkan %u.%u.%u, driver %#x, vendor %#x device %#x%s%s", i, p.deviceName,
               type_name(p.deviceType), VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion),
               VK_API_VERSION_PATCH(p.apiVersion), p.driverVersion, p.vendorID, p.deviceID, ok ? "" : " - unusable: ",
               ok ? "" : why);
    }
    return (int)n;
}

// The devices that can run the game, for the settings menu's graphics card row (cfg_hooks.h CFG_LIST_GPUS: value
// the device's number, name its own; CFG_CAP_SEVERAL_GPUS: more than one). Written once by pick, before the menu runs.
static struct {
    int n, index[16];
    char name[16][VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
} g_usable;

static int several_gpus(void *ctx) {
    (void)ctx;
    return g_usable.n > 1;
}

static int list_gpus(void *ctx, int i, char *value, size_t vcap, char *name, size_t ncap) {
    (void)ctx;
    if (i < 0 || i >= g_usable.n) return 0;
    snprintf(value, vcap, "%d", g_usable.index[i]), snprintf(name, ncap, "%s", g_usable.name[i]);
    return 1;
}

void vk_ctx_device_text(char *name, size_t ncap, char *driver, size_t dcap) {
    snprintf(name, ncap, "%s", g_vk.pd ? g_vk.props.deviceName : "");
    snprintf(driver, dcap, "%s%s%s", g_vk.pd ? g_vk.driver.driverName : "", g_vk.pd ? " " : "",
             g_vk.pd ? g_vk.driver.driverInfo : "");
}

static int pick(const VkCtxOptions *o, char *why, unsigned cap) {
    VkPhysicalDevice pd[16];
    uint32_t n = list(pd, 16);
    if (!n) {
        snprintf(why, cap, "no Vulkan device on this PC (install the GPU's driver)");
        return 0;
    }
    g_usable.n = 0;
    vk_ctx_list_devices();
    int best = -1, best_rank = -1;
    char reasons[512] = "";
    for (uint32_t i = 0; i < n; i++) {
        int chosen = o->device_index < 0 || (uint32_t)o->device_index == i;
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        VkCaps c;
        char r[256];
        if (!vk_caps_probe(pd[i], &c, r, sizeof r)) {
            size_t l = strlen(reasons);
            if (chosen) snprintf(reasons + l, sizeof reasons - l, "%s%s", l ? "; " : "", r);
            continue;
        }
        if (g_usable.n < 16) {
            g_usable.index[g_usable.n] = (int)i;
            snprintf(g_usable.name[g_usable.n++], sizeof g_usable.name[0], "%s", p.deviceName);
        }
        if (chosen && rank(p.deviceType) > best_rank) best = (int)i, best_rank = rank(p.deviceType);
    }
    cfg_capability_provide(CFG_CAP_SEVERAL_GPUS, several_gpus, NULL);
    cfg_list_provide(CFG_LIST_GPUS, list_gpus, NULL);
    if (best < 0) {
        if (o->device_index >= 0 && (uint32_t)o->device_index >= n)
            snprintf(why, cap, "--vk-device %d: this PC has %u Vulkan devices (0-%u)", o->device_index, n, n - 1);
        else snprintf(why, cap, "no usable Vulkan device: %s", reasons);
        return 0;
    }
    g_vk.pd = pd[best];
    char r[256];
    vk_caps_probe(g_vk.pd, &g_vk.caps, r, sizeof r);
    g_vk.caps.validation = o->validation && g_vk.messenger;
    g_vk.caps.debug_utils = vkSetDebugUtilsObjectNameEXT != NULL;
    g_vk.driver = (VkPhysicalDeviceDriverProperties){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &g_vk.driver};
    vkGetPhysicalDeviceProperties2(g_vk.pd, &p2);
    g_vk.props = p2.properties;
    vkGetPhysicalDeviceMemoryProperties(g_vk.pd, &g_vk.memp);
    rt_say("vk: using device %d: %s (%s), driver %s %s, Vulkan %u.%u.%u%s", best, g_vk.props.deviceName,
           type_name(g_vk.props.deviceType), g_vk.driver.driverName, g_vk.driver.driverInfo,
           VK_API_VERSION_MAJOR(g_vk.props.apiVersion), VK_API_VERSION_MINOR(g_vk.props.apiVersion),
           VK_API_VERSION_PATCH(g_vk.props.apiVersion), o->device_index >= 0 ? " (--vk-device)" : " (automatic)");
    return 1;
}

// Preserve extension and latency negotiation if the driver declines the extra queue.
// doc: docs/dev/reference/vk-present.md#the-window
static VkResult create_device(const VkDeviceCreateInfo *ci, VkDeviceQueueCreateInfo *qi) {
    VkResult r = vkCreateDevice(g_vk.pd, ci, NULL, &g_vk.dev);
    if (r != VK_SUCCESS && qi->queueCount > 1) {
        rt_log("vk: two queues refused (%s), retrying with one", vk_result_name(r));
        qi->queueCount = 1;
        g_vk.dev = VK_NULL_HANDLE;
        r = vkCreateDevice(g_vk.pd, ci, NULL, &g_vk.dev);
    }
    if (r != VK_SUCCESS) g_vk.dev = VK_NULL_HANDLE;
    return r;
}

static int make_device(const DlssExtensions *ngx, int fsr, int intel, char *why, unsigned cap) {
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.pd, &n, NULL);
    VkQueueFamilyProperties q[32];
    if (n > 32) n = 32;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.pd, &n, q);
    g_vk.qfam = UINT32_MAX;
    for (uint32_t i = 0; i < n && g_vk.qfam == UINT32_MAX; i++)
        if ((q[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
            g_vk.qfam = i;
    if (g_vk.qfam == UINT32_MAX) {
        snprintf(why, cap, "no queue family supports both graphics and compute");
        return 0;
    }
    int split = g_vk.windowed && cfg_bool("vk-present-queue") && q[g_vk.qfam].queueCount >= 2;
    float prio[] = {1.0f, 1.0f};
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, g_vk.qfam, split ? 2u : 1u, prio};
    const char **ext;
    uint32_t next;
    void *features;
    vk_caps_device_setup(g_vk.pd, &g_vk.caps, fsr, &ext, &next, &features);
    const char *xe_ext[EXT_LIMIT];
    if (intel) {
        memcpy(xe_ext, ext, next * sizeof *ext);
        if (!vk_xess_device(xe_ext, &next, EXT_LIMIT, &features))
            return make_device(ngx, fsr, 0, why, cap);
        ext = xe_ext;
    }
    VkDeviceCreateInfo ci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, features, 0, 1, &qi, 0, NULL, next, ext, NULL};
    const char *combined[EXT_LIMIT];
    VkResult r = VK_SUCCESS;
    if (ngx) {
        memcpy(combined, ext, next * sizeof *combined);
        uint32_t count = next;
        if (add_extensions(combined, &count, ngx->device, ngx->devices, g_vk.pd)) {
            ci.ppEnabledExtensionNames = combined;
            ci.enabledExtensionCount = count;
            r = create_device(&ci, &qi);
            if (r != VK_SUCCESS && intel) {
                vk_xess_refuse(GFX_UPSCALE_WHY_DRIVER, "combined XeSS device request refused");
                return make_device(ngx, fsr, 0, why, cap);
            }
            if (r != VK_SUCCESS) {
                g_vk.dev = VK_NULL_HANDLE;
                char msg[150];
                snprintf(msg, sizeof msg, "NGX device extension request refused (%s)", vk_result_name(r));
                vk_dlss_refuse_as(GFX_UPSCALE_WHY_DRIVER, msg);
            }
        }
    }
    if (!g_vk.dev) {
        ci.ppEnabledExtensionNames = ext;
        ci.enabledExtensionCount = next;
        r = create_device(&ci, &qi);
    }
    if (r != VK_SUCCESS && intel) {
        vk_xess_refuse(GFX_UPSCALE_WHY_DRIVER, "XeSS device requirements refused");
        return make_device(ngx, fsr, 0, why, cap);
    }
    if (r != VK_SUCCESS && g_vk.caps.latency) {
        rt_say("vk: driver pacing device setup refused (%s); retrying with own pacing", vk_result_name(r));
        g_vk.caps.latency = VK_LAT_OWN;
        return make_device(ngx, fsr, 0, why, cap);
    }
    if (r != VK_SUCCESS && fsr && (g_vk.caps.fsr_matrix || g_vk.caps.fsr_derivatives)) {
        vk_fsr_device_error(r);
        vk_caps_device_setup(g_vk.pd, &g_vk.caps, 0, &ext, &next, &features);
        ci.pNext = features;
        ci.ppEnabledExtensionNames = ext;
        ci.enabledExtensionCount = next;
        r = create_device(&ci, &qi);
    }
    if (r != VK_SUCCESS) {
        snprintf(why, cap, "vkCreateDevice failed: %s", vk_result_name(r));
        return 0;
    }
    if (!vk_load_device(g_vk.dev, why, cap)) return 0;
    vkGetDeviceQueue(g_vk.dev, g_vk.qfam, 0, &g_vk.queue);
    g_vk.present_queue = g_vk.queue;
    if (qi.queueCount > 1) vkGetDeviceQueue(g_vk.dev, g_vk.qfam, 1, &g_vk.present_queue);
    if (g_vk.windowed) rt_log("vk: presentation uses %s queue in family %u",
                              g_vk.present_queue == g_vk.queue ? "the graphics" : "a separate", g_vk.qfam);
    for (uint32_t i = 0; i < ci.enabledExtensionCount; i++) rt_log("vk: device extension %s", ci.ppEnabledExtensionNames[i]);
    return 1;
}

static void close_instance(void) {
    if (g_vk.messenger && vkDestroyDebugUtilsMessengerEXT)
        vkDestroyDebugUtilsMessengerEXT(g_vk.inst, g_vk.messenger, NULL);
    if (g_vk.inst) vkDestroyInstance(g_vk.inst, NULL);
    g_vk = (VkCtx){0};
}

int vk_ctx_init(const VkCtxOptions *o, char *why, unsigned cap) {
    if (g_vk.dev) return 1;
    if (!vk_load_global(why, cap)) return 0;
    // Select the adapter before opening optional libraries. Recreate the instance only for an eligible
    // engine that needs its own extensions, with the plain instance as the fallback.
    if (!make_instance(o, NULL, why, cap) || !pick(o, why, cap)) { close_instance(); return 0; }
    uint32_t vendor = g_vk.props.vendorID;
    int intel = o->probe_xess && (!o->menu_engines || vk_upscale_allowed(vendor, "xess")) && vk_xess_prepare();
    int fsr = o->probe_fsr && (!o->menu_engines || vk_upscale_allowed(vendor, "fsr"));
    if (intel) {
        close_instance();
        if (!make_instance(o, NULL, why, cap) || !pick(o, why, cap) || g_vk.props.vendorID != vendor) {
            close_instance();
            vk_xess_refuse(GFX_UPSCALE_WHY_DRIVER, "XeSS instance setup failed");
            intel = 0;
            if (!make_instance(o, NULL, why, cap) || !pick(o, why, cap)) { vk_ctx_destroy(); return 0; }
        }
    }
    const DlssExtensions *ngx = NULL;
    if (o->probe_dlss && (!o->menu_engines || vk_upscale_allowed(vendor, "dlss")))
        ngx = vk_dlss_prepare(g_vk.caps.ngx_candidate, vk_ngx_open, cfg_str("vk-dlss-path"));
    if (ngx && ngx->instances) {
        // Device eligibility is only known after Vulkan has enumerated the baseline instance.
        close_instance();
        if (!make_instance(o, ngx, why, cap) || !pick(o, why, cap) || !g_vk.caps.ngx_candidate) {
            close_instance();
            if (!strcmp(vk_dlss_status(), "waiting for Vulkan device"))
                vk_dlss_refuse_as(GFX_UPSCALE_WHY_DRIVER, "NGX instance extension request refused");
            ngx = NULL;
            if (!make_instance(o, NULL, why, cap) || !pick(o, why, cap)) { vk_dlss_stop(); return 0; }
        }
    }
    if (!make_device(ngx, fsr, intel, why, cap)) { vk_ctx_destroy(); return 0; }
    vk_caps_log(&g_vk.caps);
    return 1;
}

void vk_ctx_destroy(void) {
    vk_xess_stop();
    vk_fsr_stop();
    vk_dlss_stop();
    if (g_vk.dev) vkDestroyDevice(g_vk.dev, NULL);
    close_instance();
}
