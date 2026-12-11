// Driver-core ABI used by the Vulkan DLSS provider. See vk-backend.md#ngx-abi.
#pragma once
#include <stdbool.h>
#include <wchar.h>
#include "backend/gfx_upscale.h"
#include "vk_view.h"

typedef uint32_t NgxResult;
enum { NGX_SUCCESS = 1 };
typedef struct NgxHandle NgxHandle;
typedef struct { void (*const *methods)(void); } NgxParams;
typedef struct {
    const wchar_t *const *paths;
    unsigned count;
    void *internal;
    void (*log)(const char *, int, int);
    int level;
    bool exclusive;
} NgxCommon;
typedef struct {
    VkImageView view;
    VkImage image;
    VkImageSubresourceRange range;
    VkFormat format;
    unsigned width, height;
    int type;
    bool writable;
} NgxImage;
_Static_assert(offsetof(NgxImage, type) == 48 && sizeof(NgxImage) == 56, "NGX 64-bit image ABI");
_Static_assert(offsetof(NgxCommon, internal) == 16 && sizeof(NgxCommon) == 40, "NGX 1.5 common info ABI");

typedef struct {
    NgxResult (*extensions)(unsigned *, const char ***, unsigned *, const char ***);
    NgxResult (*init)(const char *, int, const char *, const wchar_t *, VkInstance, VkPhysicalDevice, VkDevice,
                      PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, unsigned, const NgxCommon *);
    NgxResult (*capabilities)(NgxParams **);
    NgxResult (*allocate)(NgxParams **);
    NgxResult (*dispose)(NgxParams *);
    NgxResult (*create)(VkCommandBuffer, int, NgxParams *, NgxHandle **);
    NgxResult (*evaluate)(VkCommandBuffer, const NgxHandle *, const NgxParams *, void *);
    NgxResult (*release)(NgxHandle *);
    NgxResult (*shutdown)(VkDevice, unsigned *remaining);   // driver core writes its reference count
} NgxApi;

#ifdef _WIN32
enum { NGX_SP = 0, NGX_SI = 3, NGX_SU = 4, NGX_SF = 6, NGX_GP = 8, NGX_GI = 11, NGX_GU = 12 };
#else
enum { NGX_SF = 1, NGX_SU = 3, NGX_SI = 4, NGX_SP = 7, NGX_GU = 11, NGX_GI = 12, NGX_GP = 15 };
#endif

#define NGX_SET(name, slot, type) \
    static inline void name(NgxParams *p, const char *key, type value) { \
        ((void (*)(NgxParams *, const char *, type))p->methods[slot])(p, key, value); \
    }
NGX_SET(ngx_uint, NGX_SU, unsigned)
NGX_SET(ngx_int, NGX_SI, int)
NGX_SET(ngx_float, NGX_SF, float)
NGX_SET(ngx_pointer, NGX_SP, void *)
#undef NGX_SET
#define NGX_GET(name, slot, type) \
    static inline int name(const NgxParams *p, const char *key, type *out) { \
        return ((NgxResult (*)(const NgxParams *, const char *, type *))p->methods[slot])(p, key, out) == NGX_SUCCESS; \
    }
NGX_GET(ngx_read_int, NGX_GI, int)
NGX_GET(ngx_read_uint, NGX_GU, unsigned)
NGX_GET(ngx_read_pointer, NGX_GP, void *)
#undef NGX_GET

typedef struct {
    NgxApi api;
    void *library;
    wchar_t directory[2048];
} NgxLibrary;
// On success the driver will load the feature from directory during init. A refusal's reason is returned and its class
// (not installed, the files, the driver) written to *why for the settings menu (gfx_upscale.h).
typedef const char *(*NgxLoader)(NgxLibrary *, const char *explicit_path, GfxUpscaleWhy *why);
const char *vk_ngx_open(NgxLibrary *lib, const char *explicit_path, GfxUpscaleWhy *why);
