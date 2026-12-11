// Load the provider and loader from the same selected directory before binding the FidelityFX API.
#include <string.h>
#include "platform/platform.h"
#include "vk_ffx.h"
#include "vk_vendor_lib.h"

#ifdef _WIN32
#define LOADER "amd_fidelityfx_loader_vk.dll"
#define UPSCALER "amd_fidelityfx_upscaler_vk.dll"
#endif

// doc: docs/dev/reference/vk-backend.md#fidelityfx-vulkan
const char *vk_ffx_open(FfxLibrary *lib, const char *directory, GfxUpscaleWhy *why) {
#ifdef _WIN32
    char loader[2300], upscaler[2300];
    *why = GFX_UPSCALE_WHY_FILES;
    if (strcmp(directory, "auto")) {
        if (!plat_path_absolute(directory) || !vk_vendor_path(loader, sizeof loader, directory, LOADER))
            return "vk-fsr-path needs an absolute directory containing the AMD pair";
    } else if (!vk_vendor_find(loader, sizeof loader, LOADER, UPSCALER)) {
        *why = GFX_UPSCALE_WHY_NOT_INSTALLED;
        return "AMD runtime pair missing (install FSR or set vk-fsr-path)";
    }
    strcpy(upscaler, loader);
    char *end = strrchr(upscaler, '/');   // vk_vendor_path supplies the final separator
    if ((size_t)(end + 1 - upscaler) + sizeof UPSCALER > sizeof upscaler) return "AMD library path too long";
    strcpy(end + 1, UPSCALER);
    if (!plat_file_exists(loader) || !plat_file_exists(upscaler)) return "AMD runtime pair missing from vk-fsr-path";
    lib->upscaler = plat_lib_open_local(upscaler);
    if (!lib->upscaler) return "AMD upscaler could not be loaded";
    lib->loader = plat_lib_open_local(loader);
    if (!lib->loader) return "AMD loader could not be loaded";
#define BIND(field, name) \
    if (!(lib->field = (__typeof__(lib->field))plat_lib_sym(lib->loader, name))) return "AMD loader lacks " name
    BIND(query, "ffxQuery");
    BIND(create, "ffxCreateContext");
    BIND(destroy, "ffxDestroyContext");
    BIND(dispatch, "ffxDispatch");
#undef BIND
    return NULL;
#else
    (void)lib;
    (void)directory;
    *why = GFX_UPSCALE_WHY_SYSTEM;
    return "AMD publishes no Linux Vulkan runtime for FSR SDK 2.4.0";
#endif
}
