// nn::vi: the display, its layer and the layer's native window, overridden by name. doc: docs/dev/reference/vi.md
//
// What the console does: nn::vi opens the default display (the TV when docked), creates a layer on it and hands the
// layer's native window to NVN (nvnWindowBuilderSetNativeWindow), which queues the window's textures to it.
// QueryDisplayBufferMaxResolution answers the largest swap-chain size the display takes: 0 720p, 1 1080p, 2 1440p,
// 3 2160p (facts from nxnative docs/reference/services.md); it refuses a display that is not the SDK's default one
// with 0x272.
// What we do: one display, the docked console's TV (--tv-lines, 1440 by default), and layers that are host objects;
// the native window is an opaque handle that the NVN front end keeps (presenting is NVN's: nvn_window.c). The game
// only passes these objects back, and each call checks them.
#include "overrides.h"

#include <string.h>

#include "abi.h"
#include "base/cfg.h"
#include "base/log.h"
#include "dispatch.h"

#define VI_FAILED 0x272u   // what the SDK returns for a display that is not its default one
#define MAX_LAYERS 8

typedef struct { uint32_t magic, open; } ViDisplay;
typedef struct { uint32_t magic, live; uint64_t native; } ViLayer;
typedef struct { uint32_t magic, layer; } ViNativeWindow;

static ViDisplay g_display = {0x50534956u, 0};   // "VISP"
static ViLayer g_layers[MAX_LAYERS];
static ViNativeWindow g_windows[MAX_LAYERS];
static int g_init;

static ViDisplay *display_of(uint64_t p, const char *proc) {
    if (p != (uint64_t)(uintptr_t)&g_display || !g_display.open) rt_fatal("nn::vi::%s: %#llx is not the open display", proc, (unsigned long long)p);
    return &g_display;
}

static ViLayer *layer_of(uint64_t p, const char *proc) {
    for (int i = 0; i < MAX_LAYERS; i++)
        if (p == (uint64_t)(uintptr_t)&g_layers[i] && g_layers[i].live) return &g_layers[i];
    rt_fatal("nn::vi::%s: %#llx is not a live layer", proc, (unsigned long long)p);
}

static void vi_initialize(Cpu *c) { (void)c; g_init++; }
static void vi_finalize(Cpu *c) { (void)c; if (g_init) g_init--; }

// nn::Result nn::vi::OpenDefaultDisplay(Display **out)
static void open_default_display(Cpu *c) {
    uint64_t *out = arg_p(c, 0);
    if (!g_init) rt_fatal("nn::vi::OpenDefaultDisplay before nn::vi::Initialize");
    g_display.open++;
    *out = (uint64_t)(uintptr_t)&g_display;
    ret_x(c, 0);
}

// void nn::vi::CloseDisplay(Display *display)
static void close_display(Cpu *c) { display_of(arg_x(c, 0), "CloseDisplay")->open--; }

// nn::Result nn::vi::CreateLayer(Layer **out, Display *display)
static void create_layer(Cpu *c) {
    uint64_t *out = arg_p(c, 0);
    display_of(arg_x(c, 1), "CreateLayer");
    for (int i = 0; i < MAX_LAYERS; i++)
        if (!g_layers[i].live) {
            g_layers[i] = (ViLayer){0x52594c56u, 1, (uint64_t)(uintptr_t)&g_windows[i]};   // "VLYR"
            g_windows[i] = (ViNativeWindow){0x4e574e56u, (uint32_t)i};                    // "VNWN"
            ov_resolution_layer(c);
            *out = (uint64_t)(uintptr_t)&g_layers[i];
            rt_log("vi: layer %d created on the default display", i);
            ret_x(c, 0);
            return;
        }
    rt_fatal("nn::vi::CreateLayer: more than %d layers", MAX_LAYERS);
}

static void destroy_layer(Cpu *c) { layer_of(arg_x(c, 0), "DestroyLayer")->live = 0; }

// nn::Result nn::vi::GetNativeWindow(NativeWindowHandle *out, Layer *layer)
static void get_native_window(Cpu *c) {
    uint64_t *out = arg_p(c, 0);
    *out = layer_of(arg_x(c, 1), "GetNativeWindow")->native;
    ret_x(c, 0);
}

// nn::Result nn::vi::QueryDisplayBufferMaxResolution(BufferMaxResolution *out, const Display *display)
static void query_buffer_max_resolution(Cpu *c) {
    uint32_t *out = arg_p(c, 0);
    if (arg_x(c, 1) != (uint64_t)(uintptr_t)&g_display) {
        ret_x(c, VI_FAILED);
        return;
    }
    long long lines = cfg_int("tv-lines");
    *out = ov_resolution_query(c, lines >= 2160 ? 3 : lines >= 1440 ? 2 : lines >= 1080 ? 1 : 0);
    ret_x(c, 0);
}

#define WHY "the display service (vi, gs) is not emulated: NVN's window presents (decision 0007)"
const OvrEntry ov_vi_entries[] = {
    {"_ZN2nn2vi10InitializeEv", vi_initialize, WHY, "test_gfx"},
    {"_ZN2nn2vi8FinalizeEv", vi_finalize, WHY, "test_gfx"},
    {"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", open_default_display, WHY, "test_gfx"},
    {"_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", close_display, WHY, "test_gfx"},
    {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", create_layer, WHY, "test_gfx"},
    {"_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", destroy_layer, WHY, "test_gfx"},
    {"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", get_native_window, WHY, "test_gfx"},
    {"_ZN2nn2vi31QueryDisplayBufferMaxResolutionEPNS0_19BufferMaxResolutionEPKNS0_7DisplayE",
     query_buffer_max_resolution, WHY, "test_gfx"},
};
const int ov_vi_count = (int)(sizeof ov_vi_entries / sizeof *ov_vi_entries);
