// NVNwindow: the swap chain between the game and the display, paced at 60 Hz. doc: docs/dev/reference/frame-pipeline.md#presenting
//
// What the console does: the window's textures go round between the game and the display. A presented texture shows
// from the next vertical blank (60 Hz) at or after the present interval, and comes back to the game when the next
// one replaces it; acquiring a texture still on screen waits. The driver's window object holds the native window
// (+8), the crop (+0x10), the texture count (+0x20, at most 4), the active count (+0x24), the present interval (+0x28),
// the HDR metadata (+0x38) and the textures (+0x68); its getters, SetCrop and SetNumActiveTextures are its own code.
// What we do: Initialize writes those fields as the driver does (and its tag at +0x210, a word none of them reaches),
// so the driver's own procedures run on them (kind D). The display is a host clock: present slots one period
// (1/60 s) times the interval apart; a present late by less than a period is shown at once with the phase kept
// (late-frame = now) or takes the next slot (late-frame = slot, the console's rule); later than that starts a new
// phase; interval 0 shows at once (nvn_pace.c). A texture comes back when the next present replaces it on screen
// (that present's slot): AcquireTexture waits until then, and with low-latency on until the next slot minus what a
// frame needs (nvn_pace.c); its sync is signaled when it returns (the console's sync can signal after the call
// returns, letting the CPU run ahead a little further).
// Idea from mkw-recomp 6de36c19 runtime/gfx/nvn (window pacing), MIT; the code is new.
#include <stdint.h>
#include <string.h>

#include "gfx_backend.h"
#include "nvn_pace.h"
#include "nvn_work.h"

#define WINDOW_BYTES 0x218
#define WINDOW_TAG_OFF 0x210
#define MAX_TEXTURES 4
#define ON_SCREEN UINT64_MAX

struct NvnWindow {
    NvnHead h;
    int next;                          // the texture AcquireTexture gives next
    int shown;                         // the texture on screen, -1 none
    uint64_t back_at[MAX_TEXTURES];    // when each texture comes back from the display (nvn_now_ns); ON_SCREEN
    uint64_t acquired[MAX_TEXTURES];   // when AcquireTexture last returned each texture (low latency's measure)
    NvnPace pace;                      // the slots: the phase, late presents, new phases
    uint64_t frames;
};

FAMILY_DEFINE(nvn_fam_window, "window", 0x4e574e4eu, WINDOW_TAG_OFF, NvnWindow);

static uint64_t g_frames;
uint64_t nvn_window_frames(void) { return __atomic_load_n(&g_frames, __ATOMIC_RELAXED); }

static int32_t field32(const void *w, int off) { int32_t v; memcpy(&v, (const uint8_t *)w + off, 4); return v; }
static const void *texture_at(const void *w, int i) {
    uint64_t t;
    memcpy(&t, (const uint8_t *)w + 0x68 + 8 * i, 8);
    return (const void *)(uintptr_t)t;
}

// NVNboolean nvnWindowInitialize(NVNwindow *window, const NVNwindowBuilder *builder). The builder (the driver's
// layout): +8 device, +0x10 texture count, +0x14 active count, +0x18 native window, +0x20 interval - 1,
// +0x28 textures, +0x30 HDR metadata (0x30 bytes).
NVN_HOST(nvnWindowInitialize) {
    uint8_t *g = arg_p(c, 0);
    const uint8_t *b = arg_p(c, 1);
    int32_t n = field32(b, 0x10), active = field32(b, 0x14), interval = field32(b, 0x20) + 1, minus1 = -1;
    uint64_t textures;
    memcpy(&textures, b + 0x28, 8);
    if (n < 1 || !textures) nvn_fail("nvnWindowInitialize", "%d textures at %#llx", n, (unsigned long long)textures);
    if (n > MAX_TEXTURES) n = MAX_TEXTURES;   // the driver keeps at most 4
    memset(g, 0, WINDOW_BYTES);
    memcpy(g, b + 8, 8);                       // device
    memcpy(g + 8, b + 0x18, 8);                // native window
    memcpy(g + 0x20, &n, 4);
    memcpy(g + 0x2c, &minus1, 4), memcpy(g + 0x30, &minus1, 4);
    memcpy(g + 0x38, b + 0x30, 0x30);          // HDR display and content metadata
    for (int i = 0; i < n; i++) {
        uint64_t t;
        memcpy(&t, (const uint8_t *)(uintptr_t)textures + 8 * i, 8);
        nvn_texture_of((const void *)(uintptr_t)t, "nvnWindowInitialize");
        memcpy(g + 0x68 + 8 * i, &t, 8);
    }
    const NvnTexture *t0 = nvn_texture_of(texture_at(g, 0), "nvnWindowInitialize");
    int32_t crop[4] = {0, 0, (int32_t)t0->d.width, (int32_t)t0->d.height};
    memcpy(g + 0x10, crop, sizeof crop);
    if (!active) active = n;
    memcpy(g + 0x24, &active, 4);
    memcpy(g + 0x28, &interval, 4);
    NvnWindow *w = nvn_obj_new(&nvn_fam_window, g);
    w->shown = -1;
    rt_log("nvn: window: %d textures (%d active) of %dx%d format %#x, interval %d", n, active, crop[2], crop[3],
           t0->d.format, interval);
    ret_x(c, 1);
}

NVN_HOST(nvnWindowFinalize) { nvn_obj_free(&nvn_fam_window, arg_p(c, 0), "nvnWindowFinalize"); }
NVN_HOST(nvnWindowSetDebugLabel) { nvn_label(&((NvnWindow *)nvn_obj_get(&nvn_fam_window, arg_p(c, 0), "nvnWindowSetDebugLabel"))->h, arg_p(c, 1)); }

// void nvnWindowSetPresentInterval(NVNwindow *window, int interval): the driver asks the display to change it and
// keeps the value when it may (an interval of 0 to 4 here, as the console's display accepts).
NVN_HOST(nvnWindowSetPresentInterval) {
    uint8_t *g = arg_p(c, 0);
    nvn_obj_get(&nvn_fam_window, g, "nvnWindowSetPresentInterval");
    int32_t v = nvn_arg_i32(c, 1);
    if (v < 0 || v > 4) nvn_note("nvnWindowSetPresentInterval", "interval %d refused", v);
    else memcpy(g + 0x28, &v, 4);
}

// void nvnWindowSet{HdrDisplay,HdrContent}Metadata(...): floats, kept where the driver's getters read them.
NVN_HOST(nvnWindowSetHdrDisplayMetadata) {
    uint8_t *g = arg_p(c, 0);
    nvn_obj_get(&nvn_fam_window, g, "nvnWindowSetHdrDisplayMetadata");
    float v[10];
    for (int i = 0; i < 8; i++) v[i] = arg_s(c, i);
    const float *stack = (const float *)(uintptr_t)c->sp;   // the 9th and 10th float arguments: 8-byte stack slots
    v[8] = stack[0], v[9] = stack[2];
    memcpy(g + 0x38, v, sizeof v);
}
NVN_HOST(nvnWindowSetHdrContentMetadata) {
    uint8_t *g = arg_p(c, 0);
    nvn_obj_get(&nvn_fam_window, g, "nvnWindowSetHdrContentMetadata");
    float v[2] = {arg_s(c, 0), arg_s(c, 1)};
    memcpy(g + 0x60, v, sizeof v);
}

// NVNwindowAcquireTextureResult nvnWindowAcquireTexture(NVNwindow *window, NVNsync *sync, int *index)
NVN_HOST(nvnWindowAcquireTexture) {
    uint8_t *g = arg_p(c, 0);
    NvnWindow *w = nvn_obj_get(&nvn_fam_window, g, "nvnWindowAcquireTexture");
    NvnSync *s = nvn_sync_of(arg_p(c, 1), "nvnWindowAcquireTexture");
    int32_t *out = arg_p(c, 2);
    int active = field32(g, 0x24);
    if (active < 1 || active > field32(g, 0x20)) nvn_fail("nvnWindowAcquireTexture", "%d active textures", active);
    int i = w->next % active;
    uint64_t now = nvn_now_ns();
    if (w->back_at[i] == ON_SCREEN)   // the console's acquire would wait for a present that cannot come
        nvn_fail("nvnWindowAcquireTexture", "texture %d is on screen and no other texture can replace it", i);
    uint64_t at = w->back_at[i];
    int interval = field32(g, 0x28);
    if (nvn_jit_on() && interval && w->pace.phase) {   // low latency: no earlier than the frame needs before its slot
        uint64_t jit = nvn_jit_start(nvn_jit(), w->pace.phase + (uint64_t)interval * NVN_PERIOD_NS);
        if (jit > at) at = jit;
    }
    if (at > now) {
        NVN_WAIT_BEGIN();
        plat_sleep_until(plat_now_ns() + (at - now));   // precise-wait: kernel.md#sleeping-until-a-deadline
        NVN_WAIT_END();
    }
    w->acquired[i] = nvn_now_ns();
    w->next = (i + 1) % active;
    nvn_work_lock();
    uint64_t v = gfx_backend()->fence();
    nvn_work_unlock();
    nvn_sync_fence(s, v);
    *out = i;
    ret_x(c, NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS);
}

uint64_t nvn_window_present(uint64_t queue_serial, const void *window, int index) {
    (void)queue_serial;
    NvnWindow *w = nvn_obj_get(&nvn_fam_window, window, "nvnQueuePresentTexture");
    if (index < 0 || index >= field32(window, 0x20)) nvn_fail("nvnQueuePresentTexture", "texture %d of %d", index, field32(window, 0x20));
    int interval = field32(window, 0x28);
    uint64_t now = nvn_now_ns(), slot = nvn_pace_slot(&w->pace, now, interval, nvn_pace_rule());
    nvn_jit_present(nvn_jit(), slot, index < MAX_TEXTURES ? w->acquired[index] : 0);
    if (w->shown >= 0 && w->shown != index) w->back_at[w->shown] = slot;
    w->back_at[index] = ON_SCREEN, w->shown = index;
    GfxPresent p = {w->h.serial, ++w->frames, 0, {0}, slot, interval};
    p.texview = nvn_texdesc_intern(nvn_texture_of(texture_at(window, index), "nvnQueuePresentTexture"), NULL);
    memcpy(p.crop, (const uint8_t *)window + 0x10, sizeof p.crop);
    gfx_backend()->present(&p);
    __atomic_add_fetch(&g_frames, 1, __ATOMIC_RELAXED);
    return slot;
}

static void report_one(void *rec, void *ctx) {
    (void)ctx;
    const NvnWindow *w = rec;
    rt_log("nvn: window %llu: %llu presents, %llu a little late (%s), %llu a period late or more (new phase)",
           (unsigned long long)w->h.serial, (unsigned long long)w->frames, (unsigned long long)w->pace.late,
           nvn_pace_rule() == NVN_LATE_SLOT ? "next slot" : "shown at once", (unsigned long long)w->pace.phase_restarts);
}
void nvn_window_report(void) {
    nvn_obj_each(&nvn_fam_window, report_one, NULL);
    nvn_jit_report("at the end");
}
