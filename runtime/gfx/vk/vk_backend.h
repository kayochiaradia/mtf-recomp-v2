// The Vulkan back end as the rest of the runtime sees it: its options and the GfxBackend it makes.
// doc: docs/dev/reference/vk-backend.md
#pragma once
#include "nvn/gfx_backend.h"

typedef struct {
    int validation;            // the Khronos validation layer (--vk-validation)
    int device_index;          // -1: automatic (discrete, then integrated, then others); else vkEnumeratePhysicalDevices'
    int window, vsync;         // a window (else off-screen); presents paced to the console's 60 Hz slots and FIFO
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
} VkConfig;

// Opens Vulkan, picks the device, starts the back end's threads. NULL with why filled (what the PC or GPU lacks, or
// what to do) when it cannot.
const GfxBackend *vk_backend_make(const VkConfig *cfg, char *why, unsigned cap);
// The devices of this PC with the index --vk-device takes (logged and printed). Returns their number, -1 without Vulkan.
int vk_backend_list_devices(char *why, unsigned cap);
// Errors and warnings the validation layer reported in this process so far (--vk-validation).
uint64_t vk_backend_validation_count(void);
