// Locate the player's optional feature and bind the installed driver's NGX core.
#include <stdio.h>
#include <string.h>
#include "vk_ngx.h"
#include "vk_vendor_lib.h"
#include "platform/plat_ngx.h"

#ifdef _WIN32
#define MODEL "nvngx_dlss.dll"
#else
#define MODEL "libnvidia-ngx-dlss.so"
#endif

static const char *find_model(NgxLibrary *lib, const char *explicit_path, GfxUpscaleWhy *why) {
    char path[2048], exe[1800];
    *why = GFX_UPSCALE_WHY_FILES;
    if (*explicit_path && strcmp(explicit_path, "auto")) {
        if (!plat_path_absolute(explicit_path) || strlen(explicit_path) >= sizeof path)
            return "vk-dlss-path needs an absolute feature library path";
        strcpy(path, explicit_path);
    } else {
        if (!vk_vendor_find(path, sizeof path, MODEL, NULL)) {
            if (!plat_exe_dir(exe, sizeof exe)) return "cannot determine executable directory";
            snprintf(path, sizeof path, "%s/libs/%s", exe, MODEL);   // older DLSS installations
        }
    }
    if (!plat_file_exists(path)) {
        if (!strcmp(explicit_path, "auto") || !*explicit_path) *why = GFX_UPSCALE_WHY_NOT_INSTALLED;
        return "feature DLL missing (install DLSS or set vk-dlss-path)";
    }
    char *name = strrchr(path, '/');
#ifdef _WIN32
    char *backslash = strrchr(path, '\\');
    if (backslash && (!name || backslash > name)) name = backslash;
#endif
    if (!name || strcmp(name + 1, MODEL)) return "feature library must be named " MODEL;
    name[1] = 0;
    return plat_ngx_directory(path, lib->directory, sizeof lib->directory / sizeof *lib->directory) ? NULL : "invalid feature path";
}

// doc: docs/dev/reference/vk-backend.md#ngx-abi
const char *vk_ngx_open(NgxLibrary *lib, const char *explicit_path, GfxUpscaleWhy *why) {
    const char *reason = find_model(lib, explicit_path, why);
    if (reason) return reason;
    *why = GFX_UPSCALE_WHY_DRIVER;   // the rest is the driver's NGX core
    lib->library = plat_ngx_core();
    if (!lib->library) return "driver NGX core missing";
#define BIND(field, symbol) \
    if (!(lib->api.field = (__typeof__(lib->api.field))plat_lib_sym(lib->library, "NVSDK_NGX_VULKAN_" symbol))) \
        return "driver NGX core lacks " symbol
    BIND(extensions, "RequiredExtensions");
    BIND(init, "Init_ProjectID_Ext");
    BIND(capabilities, "GetCapabilityParameters");
    BIND(allocate, "AllocateParameters");
    BIND(dispose, "DestroyParameters");
    BIND(create, "CreateFeature");
    BIND(evaluate, "EvaluateFeature");
    BIND(release, "ReleaseFeature");
    BIND(shutdown, "Shutdown1");
#undef BIND
    return NULL;
}
