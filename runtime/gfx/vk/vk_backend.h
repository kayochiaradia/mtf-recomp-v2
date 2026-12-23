// The Vulkan back end as the rest of the runtime sees it: its options and the GfxBackend it makes.
// doc: docs/dev/reference/vk-backend.md
#pragma once
#include "backend/gfx_overlay.h"
#include "backend/gfx_perf.h"
#include "backend/gfx_upscale.h"
#include "nvn/gfx_backend.h"

// The present-mode setting's values (docs/dev/reference/vk-present.md#present-mode).
typedef enum { VK_PM_AUTO, VK_PM_FIFO, VK_PM_MAILBOX, VK_PM_IMMEDIATE } VkPmWant;
// A present-mode value as a VkPmWant; one that is none of them is VK_PM_FIFO (the default), said once in the log.
int vk_present_mode_parse(const char *value);

typedef struct {
    int validation;           // the Khronos validation layer (--vk-validation)
    int device_index;          // -1: automatic (discrete, then integrated, then others); else vkEnumeratePhysicalDevices'
    int window;                // a window (else off-screen)
    int present_mode;          // VkPmWant: how a picture handed over at its 60 Hz slot meets the monitor's refresh
    const char *shader_dirs;   // ';'-separated folders of translated shaders (<key>.spv, <key>.json)
    const char *shader_dump;   // where the front end dumps shaders (<key>.ctl, <key>.code): translation's input
    int translate;             // a missing shader: 0 its draws are skipped, 1 translated on a worker, 2 translated at once
    const char *cache_dir;     // the pipeline cache's folder
    const char *shots, *shot_dir, *shot_prefix;   // frames saved as PNG ("120,300", "100-200/10"), where, file prefix
    const char *root;          // the project folder (the translator is run from it)
    void (*on_close)(void);    // the user closed the window (app/main.c ends the run)
    uint64_t trace_frame;      // --vk-trace: this frame's commands logged and its textures saved (0: none)
    int serial;                // --vk-serial: each job waited for after its submission (a lost GPU names its programs)
    const char *skip;          // --vk-skip: ','-separated shader key prefixes whose draws are not drawn (debugging)
    const char *trace_pixel;   // --vk-trace-pixel "x,y" (fractions of each target): its value after each traced draw
    const char *pools;         // --vk-pools: auto, import or mirror (vk-memory.md#mirrors)
    int fullscreen;            // the window starts full screen (the fullscreen setting; vk-present.md#full-screen)
    // Look for all upscaling engines, whatever the upscaler setting chose (the game: the menu offers an engine once
    // its own probe answers, vk-backend.md#the-upscaler-row); 0: only the chosen one (the self-tests' back ends).
    int upscalers;
    uint32_t submit_draws;     // draws after which a recording goes to the GPU at the next pass boundary; 0 whole
    int prepare_only;              // Setup: no game, window, optional vendor libraries or player preferences
} VkConfig;

// Opens Vulkan, picks the device, starts the back end's threads. NULL with why filled (what the PC or GPU lacks, or
// what to do) when it cannot.
const GfxBackend *vk_backend_make(const VkConfig *cfg, char *why, unsigned cap);
// Before drawing starts. Each count includes finished attempts, including unsupported entries.
// doc: docs/dev/reference/vk-pipelines.md#made-ahead
typedef struct {
    uint64_t processed, listed, motion_done, motion_total, shaders_done, shaders_total;
    uint64_t made, compute, failed, missing, unsupported, refused, shipped, motion_failed, extra_failed;
    uint64_t programs, programs_done, programs_failed, programs_skipped, libraries;
    int loading;
} VkPreparation;
int vk_backend_prepared(VkPreparation *p);
// After finish only. NULL if the driver cache was not successfully replaced on disk.
const char *vk_backend_saved_cache(void);
// Show the app's progress overlay in the game's window before boot. False if the user closed it.
int vk_backend_prepare_window(int active);
uint64_t vk_backend_prepare_shown(void);   // pictures of the preparation presented so far
// The devices of this PC with the index --vk-device takes (logged and printed). Returns their number, -1 without Vulkan.
int vk_backend_list_devices(char *why, unsigned cap);
// Errors and warnings the validation layer reported in this process so far (--vk-validation).
uint64_t vk_backend_validation_count(void);
// The overlay this back end draws over the window's picture (the settings menu's lists): gfx_overlay.h's GfxOverlay.
// doc: docs/dev/reference/ui.md#the-vulkan-overlay
const GfxOverlay *vk_overlay(void);
// What the performance monitor reads of this back end (gfx_perf.h): vk_gputime.c's GPU time per frame, the pipelines.
const GfxPerf *vk_perf(void);
// What the settings menu reads of the upscaling engines (gfx_upscale.h): vk_upscale.c's, from each engine's own probe.
// doc: docs/dev/reference/vk-backend.md#the-upscaler-row
const GfxUpscale *vk_upscale(void);
// The device in use and its driver, as text (the settings menu's About page); "" before the device is made.
void vk_ctx_device_text(char *name, size_t ncap, char *driver, size_t dcap);
// The settings the present thread applies at once (present-mode, fullscreen): their appliers registered. Before the
// settings file is read (app/main.c), made back end or not. doc: docs/dev/reference/vk-present.md#present-mode
void vk_present_settings(void);
// The Advanced tab's Vulkan settings that apply at once (vk_live.c): their appliers registered, likewise early.
void vk_live_settings(void);
