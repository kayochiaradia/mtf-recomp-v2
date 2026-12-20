// Presenting: the game's presented texture copied in stream order, then shown in a window and saved as screenshots by
// the present thread. doc: docs/dev/reference/vk-present.md
//
// The replay thread records, in the present's own job, a copy of the presented texture (its crop) into one of four
// frame images the back end owns: the game may draw into its window texture again as soon as the next present
// replaced it, so the picture must be taken in stream order. Raw bytes are copied (an sRGB texture's stored values are
// what the console's display scans out); formats other than 8-bit RGBA/BGRA are converted by a blit.
// After GPU completion the present thread saves selected screenshots and shows the host copy at its console slot,
// provider slot or on readiness. The window keeps the picture's aspect ratio (vk-present.md#variable-refresh).
// The window is opened by the present thread, which pumps its events; it never takes the mouse or keyboard.
// After the picture is scaled into the swapchain image the overlay (vk_overlay.c: the settings menu) is drawn over it;
// while the overlay shows something and the game's next frame is overdue (half a period past when it was due), the
// last picture is shown again so the menu stays live.
// The present mode and full screen change at once: the swapchain is made again on this thread
// (vk-present.md#present-mode).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "base/cfg_menu.h"
#include "base/cpu_account.h"
#include "base/log.h"
#include "base/png.h"
#include "nvn/nvn_pace.h"
#include "vk_latency.h"
#include "vk_present_slot.h"
#include "vk_scene.h"
#include "vk_view_pass.h"
#include "vk_tex_prefetch.h"

enum { SLOTS = 4, MAX_IMAGES = 8, MAX_TIMES = 1 << 20 };

typedef struct VkFrameSlot {
    VkImage img;
    VkImageView smaa_view;
    VkAlloc a;
    uint32_t w, h;
    VkFormat fmt;
    int state;                 // 0 free, 1 reserved by a job, 2 completed, 3 the present thread's
    FrameLink link;
    uint64_t seq, frame, display_ns, t_queued;
    uint64_t ready_ns, done_ns, cost_ns;   // completion publication, presenter observation, present-to-ready cost
    uint64_t t_presented;      // the game's present call (the job's enqueue on the guest thread, plat_now_ns)
    uint64_t provider_slot, slot_misses;   // this real picture's decision; zero when the console owns the wait
    int64_t slot_slack;
    int replay;
    int interval;              // the window's present interval (when the next frame is due)
    uint64_t period_ns;        // one display period (0: 1/60 s; frame-pipeline.md#pacing-above-60)
} Slot;

static VkPresentOptions g_o;
static Slot g_slot[SLOTS];
static PlatMutex g_lock;
static PlatCond g_picture_ready, g_image_free;
static int g_replay_waiting;   // only replay can wait for an image, under g_lock
static PlatThread *g_thread;
static int g_stop, g_window_open = 1, g_close;
enum { GAME, PREPARING, CANCELLED };
static int g_preparing;   // app owns close requests until the game starts (atomic)
static uint64_t g_frames, g_shots, g_dropped, g_present_cpu_ns, g_slot_waits;
static uint64_t g_clears, g_copies, g_blits;   // includes repeat presentations under the overlay
static uint64_t g_expired;   // pictures with no slot inside their bound; g_dropped counts these and the replaced ones
static uint64_t g_row_dropped, g_row_expired;   // the totals at the last row of the frame table
static uint64_t *g_times;      // per frame: present time (ns), retained for the shutdown report
static uint32_t g_ntimes;
static FILE *g_tsv;
// the present thread's own objects
static PlatWindow *g_win;
static VkSurfaceKHR g_surface;
static VkSwapchainKHR g_swap;
static VkImage g_images[MAX_IMAGES];
static VkSemaphore g_done[MAX_IMAGES];
static uint32_t g_nimages, g_sw, g_sh;
static VkFormat g_swap_fmt;
static VkSemaphore g_acquired;
static VkFence g_fence;
static VkCommandPool g_pool;
static VkCommandBuffer g_cb;
static VkPresentSlot g_grid;    // present thread only, invalidated by the session token
static Slot *g_last;            // the slot shown last (shown again while the overlay is up and no frame comes)
static uint64_t g_last_seq, g_reshown;
static uint64_t g_reshow_at;    // present thread: the last picture may be shown again from this time (plat_now_ns)
static int g_swap_latency;      // atomic: the swapchain was made with VkSwapchainLatencyCreateInfoNV
static int g_remake;            // atomic: the present mode changed: the swapchain is made again before the next picture
static int g_fullscreen = -1;   // atomic: the full-screen setting the window should be in (-1: as opened)
static int g_window_fullscreen; // what the window is in (present thread)
static uint64_t g_wsize;        // atomic: the window size wanted, width << 32 | height (0: Automatic)
static int g_wsize_pending;     // atomic: the present thread has yet to give the window that size
static uint64_t g_sizes;        // atomic: the last picture's width, height, and the size shown (16 bits each)
static uint32_t g_pace;         // atomic: the display's refresh in Hz under the window, bit 31 V-Sync (FIFO)
static PlatVrr g_vrr_want;      // atomic, written by the settings applier
static PlatDisplay g_display;    // present thread, updated before mode selection
static PlatVrr g_vrr;            // effective for the current swapchain
static VkPresentModeKHR g_mode;
static PlatMutex g_status_lock;  // only the display status text, never nested
static char g_status[128];
static VkPresentCosts g_costs;   // present thread only
static uint64_t g_cost_p95;      // published to the console's follow rule

// ---- the replay thread's side
static int is_rgba8(VkFormat f) { return f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_R8G8B8A8_SRGB; }
static int is_bgra8(VkFormat f) { return f == VK_FORMAT_B8G8R8A8_UNORM || f == VK_FORMAT_B8G8R8A8_SRGB; }

static Slot *free_slot(void) {
    plat_mutex_lock(&g_lock);
    for (;;) {
        for (int i = 0; i < SLOTS; i++)
            if (!g_slot[i].state) {
                g_slot[i].state = 1;
                plat_mutex_unlock(&g_lock);
                return &g_slot[i];
            }
        g_slot_waits++;
        g_replay_waiting = 1;
        plat_cond_wait(&g_image_free, &g_lock);
        g_replay_waiting = 0;
    }
}

static void slot_image(Slot *s, uint32_t w, uint32_t h, VkFormat fmt) {
    if (s->img && s->w == w && s->h == h && s->fmt == fmt) return;
    if (s->smaa_view) vkDestroyImageView(g_vk.dev, s->smaa_view, NULL), s->smaa_view = VK_NULL_HANDLE;
    if (s->img) vkDestroyImage(g_vk.dev, s->img, NULL), vk_mem_free(&s->a);
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, fmt, {w, h, 1}, 1, 1,
                            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VK_CHECK(vkCreateImage(g_vk.dev, &ci, NULL, &s->img));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(g_vk.dev, s->img, &r);
    if (!vk_mem_alloc(&r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &s->a, "frame image")) rt_fatal("vk: no memory for a frame");
    VK_CHECK(vkBindImageMemory(g_vk.dev, s->img, s->a.mem, s->a.off));
    s->w = w, s->h = h, s->fmt = fmt;
}

static void image_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, from, to,
                               VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
                               {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 0, NULL, 0, NULL, 1, &b};
    vkCmdPipelineBarrier2(cb, &di);
}

void vk_present_record(const GfxPresent *p, VkJob *j, VkCommandBuffer cb) {
    vk_scene_present();   // a live GTAO change can start or stop camera observation for the next frame
    vk_quality_clear(VK_NULL_HANDLE);
    vk_tex_prefetch_present();   // the budget of textures made ahead until the next present
    const VkTexView *v = vk_tex_view(p->texview, NULL, "present");
    if (v) vk_tex_mark_presented(v->tex);   // frame-pipeline.md#light-replay
    if (!v || v->aspect != VK_IMAGE_ASPECT_COLOR_BIT) {
        if (vk_view_observing()) vk_view_present(cb, j->seq, (ViewSurface){0}, (ViewSurface){0});
        if (FRAME_LINK_ON()) frame_link_event((FrameLinkEvent){.event = "no-view", .link = j->link,
            .ns = plat_now_ns(), .job = j->seq, .slot_ns = p->display_ns});
        rt_log("vk present: frame %llu: presented texture view %u cannot be shown", (unsigned long long)p->frame, p->texview);
        return;
    }
    int32_t x = p->crop[0], y = p->crop[1], w = p->crop[2], h = p->crop[3];
    if (w <= 0 || h <= 0) x = y = 0, w = (int32_t)v->width, h = (int32_t)v->height;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x + w > (int32_t)v->width) w = (int32_t)v->width - x;
    if (y + h > (int32_t)v->height) h = (int32_t)v->height - y;
    if (w <= 0 || h <= 0) {
        if (FRAME_LINK_ON()) frame_link_event((FrameLinkEvent){.event = "empty-crop", .link = j->link,
            .ns = plat_now_ns(), .job = j->seq, .slot_ns = p->display_ns});
        if (vk_view_observing()) vk_view_present(cb, j->seq, (ViewSurface){0}, (ViewSurface){0});
        return;
    }
    Slot *s = free_slot();
    j->picture = s;
    VkFormat fmt = is_bgra8(v->format) ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    slot_image(s, (uint32_t)w, (uint32_t)h, fmt);
    if (vk_tex_stale(v->tex)) vk_tex_prepare(cb, v->tex, j->arena);   // a texture never drawn: its contents from memory
    image_barrier(cb, s->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkImageSubresourceLayers src = {VK_IMAGE_ASPECT_COLOR_BIT, v->base_level, v->base_layer, 1};
    VkImageSubresourceLayers dst = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    int copied = 0;
    if (vk_view_observing()) {
        if (p->crop[2] < 0 || p->crop[3] < 0 || (p->crop[2] && p->crop[3] &&
            (x != p->crop[0] || y != p->crop[1] || w != p->crop[2] || h != p->crop[3])))
            vk_view_refuse(VIEW_CROP);
        VkRect2D crop = {{x, y}, {(uint32_t)w, (uint32_t)h}};
        ViewSurface dst = {s->img, fmt, 0, 0, crop.extent, {{0, 0}, crop.extent}, VK_IMAGE_ASPECT_COLOR_BIT};
        copied = vk_view_present(cb, j->seq, vk_view_surface(v, crop), dst);
    }
    if (!copied && (is_rgba8(v->format) || is_bgra8(v->format))) {
        VkImageCopy c = {src, {x, y, 0}, dst, {0, 0, 0}, {(uint32_t)w, (uint32_t)h, 1}};
        vkCmdCopyImage(cb, v->image, VK_IMAGE_LAYOUT_GENERAL, s->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else if (!copied) {
        VkImageBlit b = {src, {{x, y, 0}, {x + w, y + h, 1}}, dst, {{0, 0, 0}, {w, h, 1}}};
        VkImage from = vk_tex_blit_source(cb, v, src, b.srcOffsets[0], (VkExtent3D){(uint32_t)w, (uint32_t)h, 1});
        vkCmdBlitImage(cb, from, VK_IMAGE_LAYOUT_GENERAL, s->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
    }
    vk_exec_barrier(cb);
    vk_smaa_record(cb, j, s->img, &s->smaa_view, fmt, s->w, s->h);
    s->seq = j->seq, s->frame = p->frame, s->display_ns = p->display_ns, s->t_queued = plat_now_ns();
    s->link = j->link;
    s->replay = p->replay;
    s->t_presented = j->t_queued, s->interval = p->interval, s->period_ns = p->period_ns;
}

// doc: docs/dev/reference/vk-present.md#the-frame
void vk_present_ready(Slot *s, uint64_t ready_ns) {
    plat_mutex_lock(&g_lock);
    s->ready_ns = ready_ns;
    s->state = 2;
    plat_cond_signal(&g_picture_ready);
    plat_mutex_unlock(&g_lock);
}

static void release_image(Slot *s) {
    plat_mutex_lock(&g_lock);
    s->state = 0;
    if (g_replay_waiting) plat_cond_signal(&g_image_free);
    plat_mutex_unlock(&g_lock);
}

// ---- screenshots: "120,300", "100-200", "100-200/10"
int vk_shot_selected(const char *s, uint64_t frame) {
    while (s && *s) {
        char *end;
        unsigned long long a = strtoull(s, &end, 10), b = a, step = 1;
        if (end == s) return 0;
        if (*end == '-') b = strtoull(end + 1, &end, 10);
        if (*end == '/') step = strtoull(end + 1, &end, 10);
        if (frame >= a && frame <= b && step && (frame - a) % step == 0) return 1;
        s = *end == ',' ? end + 1 : NULL;
    }
    return 0;
}

static VkCommandBuffer begin(void) {
    VK_CHECK(vkResetCommandBuffer(g_cb, 0));
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                   VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkBeginCommandBuffer(g_cb, &bi));
    return g_cb;
}

typedef struct { uint64_t request, locked; } SubmitTimes;

static SubmitTimes submit_wait(VkSemaphore wait, VkSemaphore signal) {
    VK_CHECK(vkEndCommandBuffer(g_cb));
    VkCommandBufferSubmitInfo ci = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, g_cb};
    VkSemaphoreSubmitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, wait, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    VkSemaphoreSubmitInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, signal, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    VkSubmitInfo2 sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, NULL, 0, wait ? 1u : 0u, &wi, 1, &ci, signal ? 1u : 0u, &si};
    VK_CHECK(vkResetFences(g_vk.dev, 1, &g_fence));
    uint64_t request = plat_now_ns();
    plat_mutex_lock(&g_qlock);
    uint64_t locked = plat_now_ns();
    VK_CHECK(vkQueueSubmit2(g_vk.queue, 1, &sub, g_fence));
    plat_mutex_unlock(&g_qlock);
    return (SubmitTimes){request, locked};
}

static void screenshot(const Slot *s) {
    VkBuf b;
    uint64_t n = (uint64_t)s->w * s->h * 4;
    if (!vk_buf_make(&b, n, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                         VK_MEMORY_PROPERTY_HOST_CACHED_BIT, "screenshot") &&
        !vk_buf_make(&b, n, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "screenshot")) {
        rt_log("vk present: no host memory for a screenshot");
        return;
    }
    VkCommandBuffer cb = begin();
    VkBufferImageCopy c = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {s->w, s->h, 1}};
    vkCmdCopyImageToBuffer(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, b.buf, 1, &c);
    vk_exec_barrier(cb);
    submit_wait(VK_NULL_HANDLE, VK_NULL_HANDLE);
    VK_CHECK(vkWaitForFences(g_vk.dev, 1, &g_fence, VK_TRUE, ~0ull));
    uint8_t *rgb = malloc((size_t)s->w * s->h * 3);
    const uint8_t *px = b.a.map;
    int bgra = s->fmt == VK_FORMAT_B8G8R8A8_UNORM;
    for (uint64_t i = 0; i < (uint64_t)s->w * s->h; i++) {   // alpha dropped: the display shows colour only
        rgb[3 * i] = px[4 * i + (bgra ? 2 : 0)], rgb[3 * i + 1] = px[4 * i + 1], rgb[3 * i + 2] = px[4 * i + (bgra ? 0 : 2)];
    }
    char path[1400];
    snprintf(path, sizeof path, "%s/%s-f%05llu.png", g_o.shot_dir, g_o.shot_prefix, (unsigned long long)s->frame);
    plat_mkdir_p(g_o.shot_dir);
    if (png_write_rgb(path, rgb, s->w, s->h, (uint64_t)s->w * 3)) rt_log("vk present: frame %llu saved: %s", (unsigned long long)s->frame, path), g_shots++;
    else rt_log("vk present: frame %llu could not be written to %s", (unsigned long long)s->frame, path);
    free(rgb);
    vk_buf_free(&b);
}

// ---- the window and its swapchain (present thread)
// vkDeviceWaitIdle needs every queue of the device kept from other threads (the specification's host
// synchronisation rule), and the replay thread submits to ours: the queue lock is held across the wait.
static void device_idle(void) {
    plat_mutex_lock(&g_qlock);
    vkDeviceWaitIdle(g_vk.dev);
    plat_mutex_unlock(&g_qlock);
}

static void swapchain_destroy(void) {
    latency_bind(&latency_own);
    device_idle();
    vk_overlay_forget_targets();
    vk_overlay_target_size(0, 0);
    for (uint32_t i = 0; i < g_nimages; i++) vkDestroySemaphore(g_vk.dev, g_done[i], NULL);
    if (g_swap) vkDestroySwapchainKHR(g_vk.dev, g_swap, NULL);
    g_swap = VK_NULL_HANDLE, g_nimages = 0;
}

// Publish one snapshot to the Dev footer and log only changes to it.
static void display_status(PlatVrr declared) {
    char rate[24] = "?", range[32] = "?", line[sizeof g_status];
    if (g_display.min_mhz && g_display.max_mhz)
        snprintf(range, sizeof range, "%.2f-%.2f", g_display.min_mhz / 1000.0, g_display.max_mhz / 1000.0);
    if (g_display.refresh_mhz) snprintf(rate, sizeof rate, "%.2f", g_display.refresh_mhz / 1000.0);
    const char *setting = declared == PLAT_VRR_UNKNOWN ? "auto" : declared == PLAT_VRR_ON ? "on" : "off";
    const char *result = g_vrr == PLAT_VRR_UNKNOWN ? "unknown" : g_vrr == PLAT_VRR_ON ? "on" : "off";
    snprintf(line, sizeof line, "%s  %s Hz  VRR %s -> %s (%s Hz)  %s", *g_display.name ? g_display.name : "?",
             rate, setting, result, range, vk_present_mode_name(g_mode));
    plat_mutex_lock(&g_status_lock);
    int changed = strcmp(line, g_status) != 0;
    if (changed) snprintf(g_status, sizeof g_status, "%s", line);
    plat_mutex_unlock(&g_status_lock);
    if (changed) rt_log("vk present: display %s", line);
}

static int swapchain_make(void) {
    VkSurfaceCapabilitiesKHR sc;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.pd, g_surface, &sc));
    int ww, wh;
    plat_window_size(g_win, &ww, &wh);
    VkExtent2D ex = sc.currentExtent.width != UINT32_MAX ? sc.currentExtent : (VkExtent2D){(uint32_t)ww, (uint32_t)wh};
    if (!ex.width || !ex.height) return 0;   // minimized
    if (g_swap) device_idle();
    VkSurfaceFormatKHR fm[64];
    uint32_t nf = 64;
    VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.pd, g_surface, &nf, fm));
    VkSurfaceFormatKHR f = fm[0];
    for (uint32_t i = 0; i < nf; i++)   // 8-bit UNORM: the picture's bytes shown as they are (sRGB-encoded already)
        if ((fm[i].format == VK_FORMAT_B8G8R8A8_UNORM || fm[i].format == VK_FORMAT_R8G8B8A8_UNORM) &&
            fm[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            f = fm[i];
            break;
        }
    VkPresentModeKHR pm[16];
    uint32_t np = 16;
    VK_CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.pd, g_surface, &np, pm));
    int want = __atomic_load_n(&g_o.present_mode, __ATOMIC_RELAXED);
    const char *why;
    g_display = plat_window_display(g_win);
    PlatVrr declared = __atomic_load_n(&g_vrr_want, __ATOMIC_ACQUIRE);
    PlatVrr resolved = vk_vrr_resolve(declared, g_display.vrr);
    VkPresentModeKHR mode = vk_present_mode_pick(want, resolved, pm, np, &why);   // doc: vk-present.md#present-mode
    char offered[96] = "";
    for (uint32_t i = 0; i < np; i++)
        snprintf(offered + strlen(offered), sizeof offered - strlen(offered), "%s%s", i ? ", " : "",
                 vk_present_mode_name(pm[i]));
    VkPresentModeKHR asked = vk_present_mode_asked(want);
    if (asked != VK_PRESENT_MODE_MAX_ENUM_KHR && asked != mode)
        rt_say("vk present: present-mode %s: this surface does not offer %s (it offers %s): %s instead",
               vk_present_want_name(want), vk_present_mode_name(asked), offered, vk_present_mode_name(mode));
    uint32_t count = sc.minImageCount + 1;
    if (sc.maxImageCount && count > sc.maxImageCount) count = sc.maxImageCount;
    if (count > MAX_IMAGES) count = MAX_IMAGES;
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = g_surface, ci.minImageCount = count, ci.imageFormat = f.format, ci.imageColorSpace = f.colorSpace;
    ci.imageExtent = ex, ci.imageArrayLayers = 1, ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;   // the overlay draws
    ci.preTransform = sc.currentTransform, ci.presentMode = mode, ci.clipped = VK_TRUE, ci.oldSwapchain = g_swap;
    ci.compositeAlpha = sc.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                            ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                            : (VkCompositeAlphaFlagBitsKHR)(sc.supportedCompositeAlpha & -sc.supportedCompositeAlpha);
    VkSwapchainKHR old = g_swap;
    vk_overlay_forget_targets();   // its views of the old images
    latency_bind(&latency_own);   // retire guest and recorder calls before replacing the swapchain
    // The latency chain is asked for only while the mode is on (latency.md#off-is-untouched); switching it live
    // makes the swapchain again (on_low_latency).
    int reflex = g_vk.caps.latency == VK_LAT_REFLEX && latency_requested() && vk_reflex_surface(g_surface, mode);
    __atomic_store_n(&g_swap_latency, reflex, __ATOMIC_RELEASE);
    VkSwapchainLatencyCreateInfoNV latency = {VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV, NULL, VK_TRUE};
    if (reflex) ci.pNext = &latency;
    VkResult made = vkCreateSwapchainKHR(g_vk.dev, &ci, NULL, &g_swap);
    if (reflex && made != VK_SUCCESS) {
        rt_say("Reflex: swapchain request refused (%s); using own pacing", vk_result_name(made));
        ci.pNext = NULL;
        ci.oldSwapchain = VK_NULL_HANDLE;   // Vulkan retired the old chain on the first attempt
        reflex = 0;
        __atomic_store_n(&g_swap_latency, 0, __ATOMIC_RELEASE);
        made = vkCreateSwapchainKHR(g_vk.dev, &ci, NULL, &g_swap);
    }
    VK_CHECK(made);
    if (reflex && vk_reflex_attach(g_swap)) latency_bind(&vk_reflex);
    else if (g_vk.caps.latency == VK_LAT_ANTI && vkAntiLagUpdateAMD) latency_bind(&vk_anti_lag);
    else if (g_vk.caps.latency && latency_requested())
        rt_log("latency: driver command, surface mode or timeline unavailable; own pacing");
    g_grid = (VkPresentSlot){0};
    if (FRAME_LINK_ON()) frame_link_swapchain();
    if (old) {
        for (uint32_t i = 0; i < g_nimages; i++) vkDestroySemaphore(g_vk.dev, g_done[i], NULL);
        vkDestroySwapchainKHR(g_vk.dev, old, NULL);
    }
    g_nimages = MAX_IMAGES;
    VK_CHECK(vkGetSwapchainImagesKHR(g_vk.dev, g_swap, &g_nimages, g_images));
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < g_nimages; i++) VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &g_done[i]));
    g_sw = ex.width, g_sh = ex.height, g_swap_fmt = f.format;
    g_mode = mode, g_vrr = resolved;
    uint32_t hz = (g_display.refresh_mhz + 500) / 1000;
    __atomic_store_n(&g_pace, (hz & 0x7fffffffu) | (mode == VK_PRESENT_MODE_FIFO_KHR ? 0x80000000u : 0), __ATOMIC_RELAXED);
    vk_overlay_target_size(g_sw, g_sh);
    rt_log("vk present: swapchain %ux%u, %u images, %s, %s (present-mode %s: %s; the surface offers %s)", g_sw, g_sh,
           g_nimages, vk_present_mode_name(mode),
           f.format == VK_FORMAT_B8G8R8A8_UNORM ? "BGRA8" : f.format == VK_FORMAT_R8G8B8A8_UNORM ? "RGBA8" : "another format",
           vk_present_want_name(want), why, offered);
    display_status(declared);
    return 1;
}

// The window-size wanted, as the setting writes it ("auto", "WxH").
static void wsize_text(char *out, size_t cap) {
    uint64_t v = __atomic_load_n(&g_wsize, __ATOMIC_ACQUIRE);
    if (v) snprintf(out, cap, "%ux%u", (unsigned)(v >> 32), (unsigned)(v & 0xffffffffu));
    else snprintf(out, cap, "auto");
}

static void window_open(const Slot *s) {
    char why[256], size[24];
    int aw = 0, ah = 0, w, h;
    wsize_text(size, sizeof size);
    __atomic_store_n(&g_wsize_pending, 0, __ATOMIC_RELEASE);
    plat_window_work_area(NULL, &aw, &ah);   // doc: docs/dev/reference/window.md#the-size
    int fixed = vk_window_size_want(size, (int)s->w, (int)s->h, aw, ah, &w, &h);
    g_win = plat_window_open("mtf-recomp (Vulkan)", w, h, why, sizeof why);
    if (!g_win) {
        rt_say("vk present: no window (%s): the frames are drawn off-screen", why);
        g_o.window = 0;
        return;
    }
    if (fixed) plat_window_resize(g_win, w, h, 1);   // the player's size: kept in pixels across a monitor's scale
    rt_log("vk present: window-size %s: the window's drawable area asked for is %dx%d (the work area allows %dx%d)",
           size, w, h, aw, ah);
    uint64_t surf = 0;
    if (!plat_window_vk_surface(g_win, g_vk.inst, (void *)vkGetInstanceProcAddr, &surf, why, sizeof why)) {
        rt_say("vk present: no Vulkan surface for the window (%s): off-screen", why);
        plat_window_close(g_win), g_win = NULL, g_o.window = 0;
        return;
    }
    g_surface = (VkSurfaceKHR)surf;
    VkBool32 ok = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.pd, g_vk.qfam, g_surface, &ok);
    if (!ok) {
        rt_say("vk present: the GPU's graphics queue cannot present to this window: off-screen");
        g_o.window = 0;
        return;
    }
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &g_acquired));
    swapchain_make();
}

static void display_event(const Slot *s, const char *event, uint64_t ns, uint32_t image) {
    frame_link_event((FrameLinkEvent){.event = event, .link = s->link, .ns = ns, .job = s->seq,
        .slot_ns = s->display_ns, .generation = frame_link_generation(), .image = image, .window_frame = s->frame});
}

// doc: docs/dev/reference/latency.md#which-wait-paces-a-frame
static void wait_console(Slot *s) {
    uint64_t now = gfx_now_ns(), host = plat_now_ns();
    uint64_t slot = vk_present_slot(&g_grid, 0, s->display_ns, s->interval, 0, s->t_presented, now, 0);
    if (slot > now) {
        uint64_t wait = slot - now;
        plat_sleep_until(host + (wait < 100000000ull ? wait : 100000000ull));
    }
}

static uint64_t pace_frame(Slot *s) {
    s->provider_slot = s->slot_misses = 0;
    s->slot_slack = 0;
    int paced = latency_paced(s->link.latency, s->link.paced) ? s->link.paced : LAT_CONSOLE;
    VkPictureWait wait = vk_present_wait(g_swap && g_win ? g_vrr : PLAT_VRR_UNKNOWN, g_mode, paced,
                                         s->interval > 0 && s->display_ns && g_win, s->replay);
    if (wait == VK_WAIT_PROVIDER) return s->link.latency;
    if (wait == VK_WAIT_CONSOLE) wait_console(s);
    else g_grid = (VkPresentSlot){0};
    return 0;
}

static uint64_t note_cost(const Slot *s);

static void observe_picture(Slot *s) {
    s->done_ns = plat_now_ns();
    s->cost_ns = note_cost(s);
}

// Claim the whole completed prefix under the image lock. Take screenshots and release superseded images
// outside the lock. The replay thread cannot overwrite an image while its screenshot or blit reads it.
// doc: docs/dev/reference/latency.md#which-wait-paces-a-frame
static Slot *latest_picture(Slot *s, uint64_t session) {
    VkSlotCandidate images[SLOTS] = {0};
    Slot *claimed[SLOTS] = {s};
    unsigned count = 1;
    plat_mutex_lock(&g_lock);
    uint64_t completed = vk_sync_completed();
    for (int i = 0; i < SLOTS; i++) {
        Slot *p = &g_slot[i];
        if (p->state == 2)
            images[i] = (VkSlotCandidate){p->seq, p->link.paced == LAT_DISPLAY_SLOT && p->display_ns &&
                p->interval == s->interval && !p->link.new_phase ? p->link.latency : 0};
    }
    uint64_t winner = vk_present_slot_latest(images, SLOTS, s->seq, session, completed, &g_dropped);
    // Image indices wrap. Observe costs and screenshots in submission order.
    while (claimed[count - 1]->seq < winner) {
        Slot *next = NULL;
        for (int i = 0; i < SLOTS; i++)
            if (images[i].seq > claimed[count - 1]->seq && images[i].seq <= winner &&
                (!next || images[i].seq < next->seq)) next = &g_slot[i];
        next->state = 3;
        claimed[count++] = next;
    }
    plat_mutex_unlock(&g_lock);
    for (unsigned i = 1; i < count; i++) {
        Slot *old = claimed[i - 1], *next = claimed[i];
        if (FRAME_LINK_ON()) display_event(old, "slot-replaced", plat_now_ns(), 0);
        release_image(old);
        observe_picture(next);
        if (vk_shot_selected(g_o.shots, next->frame)) screenshot(next);
    }
    return claimed[count - 1];
}

// The acquired swapchain image has no source bound until the slot wait ends. A replacement can use the same
// acquire semaphore, command buffer and fence, and the provider sees only the id actually sent to WSI.
static Slot *wait_picture(Slot *s, uint64_t session) {
    if (session != latency_session()) {
        s->provider_slot = s->slot_misses = 0;
        s->slot_slack = 0;
        wait_console(s);
        return s;
    }
    uint64_t slot = s->provider_slot;
    for (;;) {
        // Free completed predecessors before sleeping, too: four occupied frame images would otherwise
        // prevent the replay thread from finishing the picture that belongs to this tick.
        uint64_t before = plat_now_ns();
        Slot *latest = latest_picture(s, session);
        if (latest != s) {
            s = latest;
            g_grid.period_ns = s->period_ns;
            slot = vk_present_slot_take(&g_grid, s->interval, s->t_presented, s->t_presented + s->cost_ns, g_costs.p80);
        } else if (before >= slot) break;
        plat_sleep_until(slot);
        if (session != latency_session()) {
            s->provider_slot = s->slot_misses = 0;
            s->slot_slack = 0;
            wait_console(s);
            return s;
        }
    }
    s->provider_slot = slot;
    s->slot_slack = g_grid.slack_ns;
    s->slot_misses = g_grid.misses;
    return s;
}

// doc: docs/dev/reference/vk-present.md#the-frame
VkPictureTransfer vk_present_transfer(VkExtent2D src, VkExtent2D dst, VkFormat from, VkFormat to) {
    // Compare before division. At 2561x1440 truncating height first would stretch a 2560x1440 picture.
    uint64_t w = dst.width, h = dst.height;
    if (w * src.height > h * src.width) w = h * src.width / src.height;
    else h = w * src.height / src.width;
    // Even a one-pixel window needs a nonempty blit.
    if (!w) w = 1;
    if (!h) h = 1;
    VkRect2D rect = {{(int32_t)((dst.width - w) / 2), (int32_t)((dst.height - h) / 2)}, {(uint32_t)w, (uint32_t)h}};
    int scale = w != src.width || h != src.height;
    return (VkPictureTransfer){rect, w != dst.width || h != dst.height, !scale && from == to, scale};
}

static void record_picture(VkCommandBuffer cb, const Slot *s, VkImage image) {
    VkPictureTransfer p = vk_present_transfer((VkExtent2D){s->w, s->h}, (VkExtent2D){g_sw, g_sh}, s->fmt, g_swap_fmt);
    uint32_t w = p.rect.extent.width, h = p.rect.extent.height;
    int32_t x = p.rect.offset.x, y = p.rect.offset.y;
    __atomic_store_n(&g_sizes, (uint64_t)s->w << 48 | (uint64_t)s->h << 32 | (uint64_t)w << 16 | h, __ATOMIC_RELAXED);
    VkImageLayout dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    image_barrier(cb, image, VK_IMAGE_LAYOUT_UNDEFINED, dst);
    if (p.bars || !s->img) {
        VkClearColorValue black = {{0, 0, 0, 1}};
        VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, image, dst, &black, 1, &all);
        if (!s->img) return;   // progress before the first game frame: just a background for the overlay
        image_barrier(cb, image, dst, dst);
        g_clears++;
    }
    VkImageSubresourceLayers layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    if (p.copy) {
        VkImageCopy c = {layer, {0, 0, 0}, layer, {x, y, 0}, {w, h, 1}};
        vkCmdCopyImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, image, dst, 1, &c);
        g_copies++;
    } else {
        // Even at native size, RGBA to BGRA needs a format conversion.
        VkImageBlit b = {layer, {{0, 0, 0}, {(int32_t)s->w, (int32_t)s->h, 1}},
                         layer, {{x, y, 0}, {x + (int32_t)w, y + (int32_t)h, 1}}};
        vkCmdBlitImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, image, dst, 1, &b,
                       p.scale ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        g_blits++;
    }
}

// Times belong to one display attempt. A later picture can replace s while the same acquired image
// is waiting for its slot. doc: docs/dev/reference/vk-present.md#frame-statistics
typedef struct {
    uint64_t acquire, slot, compose, queue, present, fence;
} ShowTimes;

static Slot *show(Slot *s, int repeat, uint64_t session, ShowTimes *times) {
    if (!g_swap && !swapchain_make()) {
        if (FRAME_LINK_ON()) display_event(s, "no-swapchain", plat_now_ns(), 0);
        return s;
    }
    uint32_t i;
    uint64_t start = plat_now_ns();
    VkResult r = vkAcquireNextImageKHR(g_vk.dev, g_swap, 1000000000ull, g_acquired, VK_NULL_HANDLE, &i);
    uint64_t acquired = plat_now_ns();
    times->acquire = acquired - start;
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
        if (r == VK_SUBOPTIMAL_KHR) {   // the acquire signalled: present nothing this time, let it be waited on
            VkCommandBuffer cb = begin();
            (void)cb;
            submit_wait(g_acquired, VK_NULL_HANDLE);
            VK_CHECK(vkWaitForFences(g_vk.dev, 1, &g_fence, VK_TRUE, ~0ull));
        }
        if (FRAME_LINK_ON()) display_event(s, "acquire-remake", plat_now_ns(), 0);
        swapchain_make();
        return s;
    }
    if (r == VK_TIMEOUT || r == VK_NOT_READY) {
        if (FRAME_LINK_ON()) display_event(s, "acquire-missed", plat_now_ns(), 0);
        return s;
    }
    if (r != VK_SUCCESS) vk_die(r, "vkAcquireNextImageKHR", __FILE__, __LINE__);
    if (session) s = wait_picture(s, session);
    uint64_t ready = session ? plat_now_ns() : acquired;
    VkCommandBuffer cb = begin();
    record_picture(cb, s, g_images[i]);
    uint64_t transferred = plat_now_ns();
    VkImageLayout layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    if (vk_overlay_visible()) layout = vk_overlay_record(cb, g_images[i], g_swap_fmt, g_sw, g_sh, layout);
    image_barrier(cb, g_images[i], layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if (FRAME_LINK_ON()) display_event(s, "blit-submit", plat_now_ns(), i);
    SubmitTimes submit = submit_wait(g_acquired, g_done[i]);
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &g_done[i], 1, &g_swap, &i};
    // The blit still runs on the graphics queue. Its per-image semaphore orders the flip on either
    // queue. Only this thread uses a separate present queue, including during device_idle().
    // doc: docs/dev/reference/vk-present.md#the-window
    int shared = g_vk.present_queue == g_vk.queue;
    uint64_t submitted = plat_now_ns();
    if (shared) plat_mutex_lock(&g_qlock);
    uint64_t flip_ns = plat_now_ns();
    if (!repeat && s->provider_slot) {
        vk_present_slot_issued(&g_grid, flip_ns);
        s->slot_slack = g_grid.slack_ns;
        s->slot_misses = g_grid.misses;
    }
    r = vk_latency_present(repeat ? (FrameLink){0} : s->link, &pi);
    uint64_t end_ns = plat_now_ns();
    if (shared) plat_mutex_unlock(&g_qlock);
    if (FRAME_LINK_ON()) {
        int success = r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
        frame_link_flip(s->link, s->seq, s->display_ns, i, s->frame, success, flip_ns, end_ns);
    }
    uint64_t wait = plat_now_ns();
    VK_CHECK(vkWaitForFences(g_vk.dev, 1, &g_fence, VK_TRUE, ~0ull));   // the frame image may be reused
    *times = (ShowTimes){acquired - start, ready - acquired, submitted - ready, flip_ns - submitted,
                         end_ns - flip_ns, plat_now_ns() - wait};
    if (times->compose > NVN_PERIOD_NS)
        rt_log("vk present: frame %llu%s composition %.2f ms: transfer recording %.2f, overlay and finish %.2f, "
               "queue lock %.2f, submit %.2f", (unsigned long long)s->frame, repeat ? " repeat" : "",
               times->compose / 1e6, (transferred - ready) / 1e6, (submit.request - transferred) / 1e6,
               (submit.locked - submit.request) / 1e6, (submitted - submit.locked) / 1e6);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) swapchain_make();
    else if (r != VK_SUCCESS) vk_die(r, "vkQueuePresentKHR", __FILE__, __LINE__);
    return s;
}

// The last picture shown again (the game's next frame is overdue while the overlay shows something: the game paused,
// or slow), so the menu over it keeps answering. Skipped when its slot was taken for a new frame meanwhile. Not
// before half a period past when the next frame was due: a picture shown again between two frames of a game at its
// pace is one more present in a FIFO queue, ahead of the next frame (vk-present.md#the-frame).
// doc: docs/dev/reference/ui.md#the-vulkan-overlay
static void reshow(void) {
    plat_mutex_lock(&g_lock);
    Slot *s = g_last && !g_last->state && g_last->img && g_last->seq == g_last_seq ? g_last : NULL;
    // A frame still on the GPU used to keep this thread inside vk_sync_wait. Do not queue a repeat ahead of it.
    for (int i = 0; i < SLOTS; i++)
        if (g_slot[i].state == 1 || g_slot[i].state == 2) s = NULL;
    if (s) s->state = 3;
    plat_mutex_unlock(&g_lock);
    if (!s) return;
    ShowTimes times = {0};
    show(s, 1, 0, &times);
    if (times.acquire + times.queue + times.present + times.fence > NVN_PERIOD_NS)
        rt_log("vk present: frame %llu repeat acquire %.2f ms, present lock %.2f ms, WSI %.2f ms, fence %.2f ms",
               (unsigned long long)s->frame, times.acquire / 1e6, times.queue / 1e6, times.present / 1e6, times.fence / 1e6);
    g_reshown++;
    g_reshow_at = plat_now_ns() + NVN_PERIOD_NS;
    release_image(s);
}

// The window given the size the setting now asks for (in full screen: the size it gets back on leaving it); a
// window already that size is left where it is. doc: docs/dev/reference/window.md#the-size
static void window_size(void) {
    if (!__atomic_exchange_n(&g_wsize_pending, 0, __ATOMIC_ACQ_REL)) return;
    char size[24];
    uint32_t pw, ph, ow, oh;
    int aw = 0, ah = 0, w, h, cw, ch;
    wsize_text(size, sizeof size);
    vk_present_sizes(&pw, &ph, &ow, &oh);
    plat_window_size(g_win, &cw, &ch);
    if (!pw || !ph) pw = (uint32_t)cw, ph = (uint32_t)ch;   // no picture yet: Automatic keeps the window as it is
    plat_window_work_area(g_win, &aw, &ah);
    int fixed = vk_window_size_want(size, (int)pw, (int)ph, aw, ah, &w, &h);
    if (g_window_fullscreen || w != cw || h != ch) plat_window_resize(g_win, w, h, fixed);
    rt_log("vk present: window-size %s: the drawable area %dx%d%s", size, w, h,
           g_window_fullscreen ? ", given when the window leaves full screen" : "");
}

// The window put in (or out of) full screen as the setting now says. doc: docs/dev/reference/vk-present.md#full-screen
static void window_mode(void) {
    int want = __atomic_load_n(&g_fullscreen, __ATOMIC_RELAXED);
    if (want >= 0 && want != g_window_fullscreen) {
        plat_window_fullscreen(g_win, want);
        g_window_fullscreen = want;
        rt_log("vk present: the window is %s", want ? "full screen (borderless, on its monitor)" : "a window again");
    }
    window_size();
}

// ---- the present thread
static Slot *next_frame(void) {   // the oldest completed frame, or NULL after 10 ms
    plat_mutex_lock(&g_lock);
    Slot *s = NULL;
    for (int tries = 0; !s && tries < 2; tries++) {
        for (int i = 0; i < SLOTS; i++)
            if (g_slot[i].state == 2 && (!s || g_slot[i].seq < s->seq)) s = &g_slot[i];
        if (!s && !g_stop && !tries) {
            static CaSite site;
            if (!site) site = ca_site("vk-present: the next frame (10 ms poll)");
            plat_cond_wait_ns(&g_picture_ready, &g_lock, 10000000ull);
            int ready = 0;
            for (int i = 0; i < SLOTS; i++) ready |= g_slot[i].state == 2;
            ca_wake(site, ready);
        }
    }
    if (s) s->state = 3;
    plat_mutex_unlock(&g_lock);
    return s;
}

// One line of <log>-vk-frames.tsv: the frame's times, its GPU work, and what the back end did since the previous
// line (pipelines made and their time, texture uploads, recording, the game's waits for the GPU): a slow frame's cause.
// doc: docs/dev/reference/vk-present.md#frame-statistics
static void table_line(const Slot *s, uint64_t done, uint64_t t, uint64_t cost, const ShowTimes *show) {
    static uint64_t last[7];
    if (!g_frames) memset(last, 0, sizeof last);   // the counters start over on each back-end start
    uint64_t now[7], failed, max_ns, cache, waits, wait_max, used;
    vk_pipe_stats(&now[0], &failed, &now[1], &max_ns, &cache);
    now[2] = vk_tex_upload_total();
    vk_sync_counters(&now[3], &now[4]);
    now[5] = vk_prewarm_made();   // pipelines made ahead, and the replay thread's waits for them (in pipeline_ms too)
    vk_pipe_ahead_stats(&waits, &now[6], &wait_max, &used);
    fprintf(g_tsv, "%llu\t%llu\t%.3f\t%.3f\t%.3f\t%.3f\t%llu\t%.2f\t%.2f\t%.2f\t%.2f\t%llu\t%.2f\t%.3f\t%llu\t%llu\t%lld\t%llu\t%llu\t%llu"
                   "\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\n",
            (unsigned long long)s->frame, (unsigned long long)s->display_ns, (done - s->t_queued) / 1e6,
            (t - done) / 1e6, t / 1e6, vk_gputime_frame(s->frame), (unsigned long long)(now[0] - last[0]),
            (now[1] - last[1]) / 1e6, (now[2] - last[2]) / 1048576.0, (now[3] - last[3]) / 1e6,
            (now[4] - last[4]) / 1e6, (unsigned long long)(now[5] - last[5]), (now[6] - last[6]) / 1e6, cost / 1e6,
            (unsigned long long)s->provider_slot, (unsigned long long)(s->provider_slot % NVN_PERIOD_NS),
            (long long)s->slot_slack, (unsigned long long)s->slot_misses,
            (unsigned long long)(g_dropped - g_expired - (g_row_dropped - g_row_expired)),
            (unsigned long long)(g_expired - g_row_expired),
            show->acquire / 1e6, show->slot / 1e6, show->compose / 1e6, show->queue / 1e6,
            show->present / 1e6, show->fence / 1e6, (s->ready_ns - s->t_queued) / 1e6, (done - s->ready_ns) / 1e6);
    g_row_dropped = g_dropped, g_row_expired = g_expired;
    memcpy(last, now, sizeof last);
}

// A paced frame's time from the game's present call to its GPU work done, into the last COSTS; their 95th percentile
// published. The completion thread's time for the frame's job: the present thread may come to a frame late (it waited
// for the slot of the one before). doc: docs/dev/reference/vk-present.md#the-frame
static uint64_t note_cost(const Slot *s) {
    uint64_t ready = s->ready_ns;
    uint64_t cost = ready > s->t_presented ? ready - s->t_presented : 0;
    if (!s->display_ns || !s->t_presented) return cost;   // a replay's unpaced frames say nothing of a game's
    vk_present_cost_sample(&g_costs, cost);
    __atomic_store_n(&g_cost_p95, g_costs.p95, __ATOMIC_RELAXED);
    return cost;
}

uint64_t vk_present_cost(void) { return __atomic_load_n(&g_cost_p95, __ATOMIC_RELAXED); }

static Slot *frame(Slot *s) {
    observe_picture(s);
    uint64_t session = pace_frame(s);
    if (vk_shot_selected(g_o.shots, s->frame)) screenshot(s);
    if (session) {
        if (s->link.new_phase) g_grid = (VkPresentSlot){0};
        g_grid.period_ns = s->period_ns;
        s->provider_slot = vk_present_slot(&g_grid, session, s->display_ns, s->interval, g_display.refresh_mhz,
                                          s->t_presented, s->t_presented + s->cost_ns, g_costs.p80);
        if (!s->provider_slot) {
            if (FRAME_LINK_ON()) display_event(s, "slot-expired", plat_now_ns(), 0);
            g_dropped++, g_expired++;
            return s;
        }
    }
    if (g_o.window && !g_win && g_window_open) window_open(s);
    ShowTimes times = {0};
    if (g_win) s = show(s, 0, session, &times), g_last = s, g_last_seq = s->seq;
    else if (FRAME_LINK_ON()) display_event(s, "no-window", plat_now_ns(), 0);
    uint64_t t = plat_now_ns();
    uint64_t period = s->period_ns ? s->period_ns : NVN_PERIOD_NS;
    g_reshow_at = t + (uint64_t)(s->interval > 0 ? s->interval : 1) * period + period / 2;
    if (g_ntimes < MAX_TIMES) g_times[g_ntimes++] = t;
    if (g_tsv) table_line(s, s->done_ns, t, s->cost_ns, &times);
    g_frames++;
    return s;
}

// Use the real swapchain so full screen, resizing and closing work during a long first preparation.
// A progress update has no frame number, pace, image slot, capture or performance sample.
// doc: docs/dev/reference/vk-pipelines.md#made-ahead
static void preparation(void) {
    if (!g_o.window || !g_window_open || plat_now_ns() < g_reshow_at || !vk_overlay_visible()) return;
    uint32_t h = (uint32_t)atoi(cfg_choice("output-lines"));
    if (!h) h = 1440;   // the initial docked picture, before the game reports the actual dimensions
    Slot blank = {.w = h * 16 / 9, .h = h};
    if (!g_win) window_open(&blank);
    if (g_win && g_o.window) {
        ShowTimes times = {0};
        show(&blank, 1, 0, &times);
        g_reshow_at = plat_now_ns() + 50000000;
    }
}

static void present_main(void *arg) {
    (void)arg;
    vk_sync_thread_mark("vk-present");
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
                                  VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g_vk.qfam};
    VK_CHECK(vkCreateCommandPool(g_vk.dev, &pi, NULL, &g_pool));
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_pool,
                                      VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VK_CHECK(vkAllocateCommandBuffers(g_vk.dev, &ai, &g_cb));
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT};
    VK_CHECK(vkCreateFence(g_vk.dev, &fi, NULL, &g_fence));
    uint64_t cpu0 = plat_thread_cpu_ns();
    for (;;) {
        uint64_t pump = plat_now_ns();
        if ((g_win && !plat_window_pump(g_win)) || __atomic_exchange_n(&g_close, 0, __ATOMIC_ACQ_REL)) {
            rt_say("vk present: the window was closed");
            if (g_win) plat_window_close(g_win), g_win = NULL;
            int status = PREPARING;
            __atomic_compare_exchange_n(&g_preparing, &status, CANCELLED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
            __atomic_store_n(&g_window_open, 0, __ATOMIC_RELEASE);
            if (status == GAME) vk_backend_window_closed();
        }
        uint64_t pumped = plat_now_ns();
        int dw, dh;
        if (g_win && plat_window_resized_by_hand(g_win, &dw, &dh)) vk_present_window_dragged(dw, dh);
        if (g_win) {
            window_mode();
            PlatDisplay current = plat_window_display(g_win);
            int remake = __atomic_exchange_n(&g_remake, 0, __ATOMIC_ACQ_REL);
            if (g_swap && (remake || vk_present_display_changed(&g_display, &current))) {
                if (!swapchain_make()) __atomic_store_n(&g_remake, 1, __ATOMIC_RELEASE);
            }
        }
        uint64_t checked = plat_now_ns();
        if (checked - pump > NVN_PERIOD_NS)
            rt_log("vk present: window messages %.2f ms, display and swapchain checks %.2f ms",
                   (pumped - pump) / 1e6, (checked - pumped) / 1e6);
        Slot *s = next_frame();
        if (!s) {
            if (__atomic_load_n(&g_preparing, __ATOMIC_ACQUIRE) == PREPARING) preparation();
            else if (g_win && vk_overlay_visible() && plat_now_ns() >= g_reshow_at) reshow();
            plat_mutex_lock(&g_lock);
            int stop = g_stop;
            int busy = 0;
            for (int i = 0; i < SLOTS; i++) busy |= g_slot[i].state == 1 || g_slot[i].state == 2;
            plat_mutex_unlock(&g_lock);
            if (stop && !busy) break;
            continue;
        }
        s = frame(s);
        release_image(s);
    }
    g_present_cpu_ns = plat_thread_cpu_ns() - cpu0;
    if (g_swap) swapchain_destroy();
    vk_reflex_stop();
    if (g_acquired) vkDestroySemaphore(g_vk.dev, g_acquired, NULL);
    if (g_surface) vkDestroySurfaceKHR(g_vk.inst, g_surface, NULL);
    if (g_win) plat_window_close(g_win), g_win = NULL;
    vkDestroyFence(g_vk.dev, g_fence, NULL);
    vkDestroyCommandPool(g_vk.dev, g_pool, NULL);
}

int vk_present_init(const VkPresentOptions *o) {
    vk_latency_reset();
    g_o = *o;
    __atomic_store_n(&g_vrr_want, vk_vrr_parse(cfg_str("vrr")), __ATOMIC_RELEASE);
    g_vrr = PLAT_VRR_UNKNOWN;
    plat_mutex_lock(&g_status_lock);
    g_status[0] = 0;
    plat_mutex_unlock(&g_status_lock);
    g_costs = (VkPresentCosts){0};
    g_clears = g_copies = g_blits = 0;
    g_dropped = g_expired = g_row_dropped = g_row_expired = 0;
    g_last = NULL, g_reshown = 0, g_reshow_at = 0, g_window_fullscreen = 0;
    __atomic_store_n(&g_cost_p95, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_remake, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_fullscreen, o->fullscreen, __ATOMIC_RELEASE);
    int ww, wh;
    if (!vk_window_size_parse(cfg_str("window-size"), &ww, &wh)) ww = wh = 0;   // the check said why: Automatic
    __atomic_store_n(&g_wsize, (uint64_t)ww << 32 | (uint64_t)wh, __ATOMIC_RELEASE);
    g_stop = 0, g_window_open = 1, g_close = 0, g_preparing = GAME;   // a back end made again in the same process
    // The shutdown report reads these after present_stop. Reuse the storage across back-end restarts.
    g_frames = g_shots = g_present_cpu_ns = g_slot_waits = g_ntimes = 0;
    if (!g_times) g_times = malloc(MAX_TIMES * sizeof *g_times);
    if (!g_times) rt_fatal("vk present: out of memory for frame times");
    char path[1300];
    snprintf(path, sizeof path, "%s", log_path());
    char *dot = strrchr(path, '.');
    if (dot) *dot = 0;
    strcat(path, "-vk-frames.tsv");   // app/frames.c writes <log>-frames.tsv (the front end's presents)
    if ((g_tsv = fopen(path, "w")))
        fprintf(g_tsv, "frame\tdisplay_ns\tqueued_to_done_ms\tdone_to_shown_ms\tshown_ms\tgpu_ms\tpipelines\tpipeline_ms"
                       "\tupload_mib\trecord_ms\tgame_wait_ms\tprewarm\tprewarm_wait_ms\tpresent_to_done_ms"
                       "\tprovider_slot_ns\tslot_phase_ns\tslot_slack_ns\tslot_misses\tslot_replaced\tslot_expired"
                       "\tacquire_ms\tslot_wait_ms\tcompose_ms\tpresent_lock_ms\twsi_ms\tfence_ms"
                       "\tqueued_to_ready_ms\tready_to_observed_ms\n");
    g_thread = plat_thread_start(present_main, NULL, 1 << 20, "vk-present");
    return g_thread != NULL;
}

int vk_present_window_open(void) { return __atomic_load_n(&g_window_open, __ATOMIC_ACQUIRE); }
int vk_backend_prepare_window(int active) {
    // The last update and a close can race. Only one path may take responsibility for shutdown.
    int status = __atomic_load_n(&g_preparing, __ATOMIC_ACQUIRE);
    while (status != CANCELLED) {
        if (__atomic_compare_exchange_n(&g_preparing, &status, active ? PREPARING : GAME, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 1;
    }
    return 0;
}
void vk_present_close(void) { __atomic_store_n(&g_close, 1, __ATOMIC_RELEASE); }

void vk_present_pace(GfxPerfCounters *c) {
    if (plat_mutex_trylock(&g_status_lock)) {
        snprintf(c->display, sizeof c->display, "%s", g_status);
        plat_mutex_unlock(&g_status_lock);
    } else c->display[0] = 0;
    uint32_t v = __atomic_load_n(&g_pace, __ATOMIC_RELAXED);
    c->refresh_hz = v & 0x7fffffffu, c->vsync = v >> 31;
}

void vk_present_sizes(uint32_t *in_w, uint32_t *in_h, uint32_t *out_w, uint32_t *out_h) {
    uint64_t v = __atomic_load_n(&g_sizes, __ATOMIC_RELAXED);
    *in_w = (uint32_t)(v >> 48), *in_h = (uint32_t)(v >> 32 & 0xffff), *out_w = (uint32_t)(v >> 16 & 0xffff);
    *out_h = (uint32_t)(v & 0xffff);
}

// ---- the settings that apply at once: the present mode (the swapchain made again with the other mode) and full
// screen (the window's style). doc: docs/dev/reference/vk-present.md#present-mode
static void on_present_mode(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int want = vk_present_mode_parse(value);
    if (__atomic_exchange_n(&g_o.present_mode, want, __ATOMIC_ACQ_REL) != want)
        __atomic_store_n(&g_remake, 1, __ATOMIC_RELEASE);
}

static void on_vrr(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    PlatVrr want = vk_vrr_parse(value);
    if (__atomic_exchange_n(&g_vrr_want, want, __ATOMIC_ACQ_REL) != want)
        __atomic_store_n(&g_remake, 1, __ATOMIC_RELEASE);
}

// Reflex needs its swapchain made with the latency chain, and without it while the mode is off: a live switch makes
// the swapchain again. doc: docs/dev/reference/latency.md#live-change
static void on_low_latency(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key, (void)value;
    if (g_vk.caps.latency == VK_LAT_REFLEX && latency_requested() != __atomic_load_n(&g_swap_latency, __ATOMIC_ACQUIRE))
        __atomic_store_n(&g_remake, 1, __ATOMIC_RELEASE);
}

static void on_fullscreen(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    __atomic_store_n(&g_fullscreen, strtol(value, NULL, 0) != 0, __ATOMIC_RELEASE);
}

// doc: docs/dev/reference/window.md#the-size
static void on_window_size(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    int w, h;
    if (!vk_window_size_parse(value, &w, &h)) return;   // its check refuses such a value before it gets here
    __atomic_store_n(&g_wsize, (uint64_t)w << 32 | (uint64_t)h, __ATOMIC_RELEASE);
    __atomic_store_n(&g_wsize_pending, 1, __ATOMIC_RELEASE);
}

void vk_present_settings(void) {
    latency_settings();
    cfg_watch("vrr", on_vrr, NULL);
    cfg_watch("present-mode", on_present_mode, NULL);
    cfg_watch("low-latency", on_low_latency, NULL);   // after latency_settings(): the mode is already stored
    cfg_watch("fullscreen", on_fullscreen, NULL);
    cfg_watch("window-size", on_window_size, NULL);
    vk_window_size_hooks();
}

void vk_present_window_wanted(char *size, size_t cap, int *pending) {
    wsize_text(size, cap);
    *pending = __atomic_load_n(&g_wsize_pending, __ATOMIC_ACQUIRE);
}

int vk_present_window_dragged(int width, int height) {
    char v[24], why[192];
    int w, h;
    snprintf(v, sizeof v, "%dx%d", width, height);
    if (!vk_window_size_parse(v, &w, &h)) {
        rt_log("vk present: the window was resized by hand to %s, outside the sizes window-size takes: not saved", v);
        return 0;
    }
    CfgStore *s = cfg_main();
    CfgSetResult r = cfg_menu_set(s, cfg_menu_row(s, "window-size"), v, why, sizeof why);
    __atomic_store_n(&g_wsize_pending, 0, __ATOMIC_RELEASE);   // the window already has that size, where it was put
    rt_log("vk present: the window was resized by hand to %s: %s", v,
           r == CFG_SET_DONE ? "saved as window-size" : r == CFG_SET_SAME ? "window-size already says so" : why);
    return r == CFG_SET_DONE;
}

void vk_present_wanted(int *present_mode, int *fullscreen, int *remake) {
    *present_mode = __atomic_load_n(&g_o.present_mode, __ATOMIC_RELAXED);
    *fullscreen = __atomic_load_n(&g_fullscreen, __ATOMIC_RELAXED);
    *remake = __atomic_load_n(&g_remake, __ATOMIC_RELAXED);
}

void vk_present_stop(void) {
    plat_mutex_lock(&g_lock);
    g_stop = 1;
    plat_cond_signal(&g_picture_ready);
    plat_mutex_unlock(&g_lock);
    if (g_thread) plat_thread_join(g_thread);
    g_thread = NULL;
    vk_smaa_stop();
    for (int i = 0; i < SLOTS; i++) {
        vkDestroyImageView(g_vk.dev, g_slot[i].smaa_view, NULL);
        g_slot[i].smaa_view = VK_NULL_HANDLE;
    }
    for (int i = 0; i < SLOTS; i++)
        if (g_slot[i].img) vkDestroyImage(g_vk.dev, g_slot[i].img, NULL), vk_mem_free(&g_slot[i].a), g_slot[i].img = VK_NULL_HANDLE;
    if (g_tsv) fclose(g_tsv), g_tsv = NULL;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

void vk_present_stats_log(void) {
    rt_log("vk present: swapchain transfers: %llu copies, %llu blits, %llu clears for bars (including repeats)",
           (unsigned long long)g_copies, (unsigned long long)g_blits, (unsigned long long)g_clears);
    rt_log("vk present: %llu frames shown or saved, %llu screenshots, %llu dropped (%llu expired; zero with "
           "low-latency off), the replay thread waited for a free frame image %llu times; present thread CPU %.1f ms "
           "(%.3f ms a frame); %llu pictures shown again under the "
           "overlay", (unsigned long long)g_frames, (unsigned long long)g_shots, (unsigned long long)g_dropped,
           (unsigned long long)g_expired, (unsigned long long)g_slot_waits, g_present_cpu_ns / 1e6,
           g_frames ? g_present_cpu_ns / 1e6 / (double)g_frames : 0.0, (unsigned long long)g_reshown);
    vk_overlay_stats_log();
    if (g_ntimes < 3) return;
    uint32_t n = g_ntimes - 1;
    uint64_t *d = malloc(n * sizeof *d);
    for (uint32_t i = 0; i < n; i++) d[i] = g_times[i + 1] - g_times[i];
    qsort(d, n, sizeof *d, cmp_u64);
    uint64_t sum = 0, over = 0;
    for (uint32_t i = 0; i < n; i++) sum += d[i], over += d[i] > 17000000ull;
    rt_log("vk present: frame times over %u frames: mean %.2f ms (%.1f fps), p50 %.2f, p90 %.2f, p99 %.2f, max %.2f ms; "
           "%llu over 17 ms", n, sum / 1e6 / n, n * 1e9 / (double)sum, d[n / 2] / 1e6, d[n * 9 / 10] / 1e6,
           d[n * 99 / 100] / 1e6, d[n - 1] / 1e6, (unsigned long long)over);
    free(d);
}
