// The Vulkan back end: the GfxBackend the front end (or the replayer) calls, over the parts of runtime/gfx/vk.
// doc: docs/dev/reference/vk-backend.md
//
// Guest threads only copy and queue: a submission's resolved records are copied into a job (the front end reuses its
// buffer), a present becomes a job of its own, objects are noted for the replay thread to make when first used. The
// fence of a submission is its job's timeline value; waits return when the completion thread has published it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/mem_account.h"
#include "vk_dlss.h"
#include "vk_fsr.h"
#include "vk_xess.h"
#include "vk_scene.h"
#include "vk_motion.h"
#include "vk_post.h"
#include "vk_view_pass.h"
#include "vk_temporal.h"
#include "nvn/nvn.h"
#include "vk_int.h"
#include "vk_target_ahead.h"
#include "vk_tex_prefetch.h"

enum { FINISH_WAIT_S = 10 };
#define FINISH_WAIT_NS (FINISH_WAIT_S * 1000000000ull)   // the longest the end of a run waits for the GPU

VkConfig g_vkcfg;
static uint64_t g_submits, g_presents, g_bytes;

// The entry gate: the end of a run (be_finish) may start while guest threads still call in (the process exits through
// kern_exit_process with the other threads running). A call that arrives after it began does nothing; a call already
// inside is waited for before anything is torn down. Waits for the GPU (be_wait) touch only the sync's lock and
// stay outside the gate.
static int g_closing, g_inside;
static int enter(void) {
    __atomic_add_fetch(&g_inside, 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&g_closing, __ATOMIC_SEQ_CST)) return 1;
    __atomic_sub_fetch(&g_inside, 1, __ATOMIC_SEQ_CST);
    return 0;
}
static void leave(void) { __atomic_sub_fetch(&g_inside, 1, __ATOMIC_SEQ_CST); }

MaRow vk_job_records_row(void) {   // a submission's records, from its copy at the submit until the GPU finished it
    static MaRow r;
    if (!r) r = ma_row(MA_HOST, "Vulkan back end: submissions' records until the GPU is done", MA_OTHER);
    return r;
}

static void be_device(const GfxDevice *d) {
    int minus_one = d->depth_mode == NVN_DEPTH_MODE_NEAR_IS_MINUS_W, lower_left = d->window_origin == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT;
    vk_tex_set_gob_order((d->flags & 0x10000) != 0);
    vk_exec_set_device_modes(minus_one, lower_left);
    rt_log("vk: device modes: depth %s%s, origin %s%s, GOB order %s", minus_one ? "-1..1" : "0..1",
           minus_one && !g_vk.caps.depth_clip_control ? " (converted to 0..1 in the shader)" : "",
           lower_left ? "lower left" : "upper left (NDC y flipped inside each viewport)", "", d->flags & 0x10000 ? "Tegra X1" : "Switch 2");
}

static void be_pool(const GfxPool *p, int alive) {
    if (!enter()) return;
    if (!alive) vk_tex_prefetch_pool(p, 0);   // first: its textures read ahead leave (a reader is waited for)
    if (alive) vk_pool_made(p);
    else vk_pool_gone(p);
    vk_tex_gc_pool(p, alive);
    if (alive) vk_tex_prefetch_pool(p, 1);
    leave();
}
static void be_map(const GfxMap *m) { vk_pool_mapped(m); }
static void be_texview(uint32_t id, const NvnTexView *v) {
    if (enter()) vk_tex_note_view(id, v), leave();
}
static void be_texture_registered(uint32_t id, const NvnTexView *v) {
    if (enter()) vk_tex_prefetch_registered(id, v), leave();
}
static void be_sampler(uint32_t id, const uint8_t *s) { (void)id, (void)s; }   // read through gfx_sampler when used
static void be_shader(const GfxShader *s) {
    if (enter()) vk_shader_note(s), leave();
}
static void be_program(const GfxProgram *p, int alive) {
    if (enter()) vk_program_note(p, alive), leave();
}

static void be_submit(const GfxSubmit *s) {
    if (!enter()) return;
    VkJob *j = calloc(1, sizeof *j);
    uint8_t *copy = NULL;   // only when the front end cannot lend the bytes
    if (j && !s->owner && (copy = malloc(s->s.bytes ? s->s.bytes : 1)) && s->s.bytes) memcpy(copy, s->s.ops, s->s.bytes);
    if (!j || (!s->owner && !copy))
        rt_fatal("vk: out of host memory for a submission of %llu bytes", (unsigned long long)s->s.bytes);
    j->kind = VKJ_SUBMIT, j->bytes = s->s.bytes, j->count = s->s.count;
    j->step = s->step, j->no_picture = s->no_picture;   // frame-pipeline.md#light-replay
    if (s->owner) gfx_stream_keep(s->owner);
    j->ops_owner = s->owner, j->ops = s->owner ? s->s.ops : copy;
    ma_add(vk_job_records_row(), (int64_t)j->bytes);
    g_submits++, g_bytes += s->s.bytes;
    vk_sync_enqueue(j);
    leave();
}

static uint64_t be_fence(void) { return vk_sync_fence(); }
static uint64_t be_completed(void) { return vk_sync_completed(); }
static uint64_t be_released(void) { return vk_sync_released(); }
static int be_wait_released(uint64_t value, uint64_t timeout_ns) { return vk_sync_wait_released(value, timeout_ns); }
static int be_wait(uint64_t value, uint64_t timeout_ns) { return vk_sync_wait(value, timeout_ns); }

static void be_present(const GfxPresent *p) {
    if (!enter()) return;
    VkJob *j = calloc(1, sizeof *j);
    if (!j) rt_fatal("vk: out of host memory");
    j->kind = VKJ_PRESENT, j->present = *p;
    g_presents++;
    vk_sync_enqueue(j);
    leave();
}

static void be_read_texels(const GfxTexels *t) {
    if (enter()) vk_tex_read_texels(t), leave();
}
static void be_write_texels(const GfxTexels *t) {
    if (enter()) vk_tex_write_texels(t), leave();
}
static void be_host_write(const GfxHostWrite *w) {
    if (enter()) vk_tex_prefetch_host_wrote(w->gpu, w->size), vk_tex_host_write(w->gpu, w->size), leave();
}

static void stats_log(void) {
    rt_log("vk: %llu submissions (%.1f MiB of records), %llu presents", (unsigned long long)g_submits,
           g_bytes / 1048576.0, (unsigned long long)g_presents);
    vk_exec_stats_log();
    vk_present_stats_log();
    vk_tex_stats_log();
    vk_tex_gc_stats_log();
    vk_mem_stats_log();
    uint64_t loaded, translated, missing, tns, made, failed, pns, pmax, cache;
    vk_shader_stats(&loaded, &translated, &missing, &tns);
    vk_pipe_stats(&made, &failed, &pns, &pmax, &cache);
    rt_log("vk: shaders %llu loaded, %llu translated at run time (%.1f s), %llu missing; pipelines %llu made "
           "(%.1f ms, longest %.1f ms), %llu failed, pipeline cache read %llu bytes; GPU memory held %.1f MiB; "
           "validation messages %llu", (unsigned long long)loaded, (unsigned long long)translated, tns / 1e9,
           (unsigned long long)missing, (unsigned long long)made, pns / 1e6, pmax / 1e6, (unsigned long long)failed,
           (unsigned long long)cache, vk_mem_device_bytes() / 1048576.0, (unsigned long long)g_vk.validation_messages);
}

// The end of a run, from whichever thread ends it, always returning (kern_exit_process then ends the process).
// doc: docs/dev/reference/vk-backend.md#the-end-of-a-run
static void be_finish(void) {
    const char *own = vk_sync_own_thread();
    if (own) {   // a fatal error on the back end's own thread: waiting for the GPU or the threads would wait for itself
        rt_log("vk: the run ends on the back end's %s thread (an error there, logged above): the GPU is not waited for "
               "and nothing is torn down", own);
        stats_log();
        return;
    }
    __atomic_store_n(&g_closing, 1, __ATOMIC_SEQ_CST);
    uint64_t end = plat_now_ns() + FINISH_WAIT_NS;
    while (__atomic_load_n(&g_inside, __ATOMIC_SEQ_CST) && plat_now_ns() < end) plat_sleep_ns(1000000);
    uint64_t want = vk_sync_fence();
    if (__atomic_load_n(&g_inside, __ATOMIC_SEQ_CST) || !vk_sync_wait(want, end > plat_now_ns() ? end - plat_now_ns() : 0)) {
        rt_log("vk: at the end of the run the GPU had finished job %llu of %llu after %.0f s (a GPU hang or a stuck "
               "back-end thread: the log's last 'vk' lines name the last job; run with --vk-validation 1 to check it): "
               "nothing is torn down", (unsigned long long)vk_sync_completed(), (unsigned long long)want,
               FINISH_WAIT_NS / 1e9);
        stats_log();
        return;
    }
    vk_dlss_join();   // either NGX worker can submit a private initialisation buffer before device idle
    vk_post_join();
    vk_present_stop();
    vk_sync_stop();
    if (vk_temporal_first) vk_temporal_stop();
    vk_view_stop();
    vk_prewarm_stop();   // no more hints before the motion compiler drains its in-flight job
    vk_motion_stop();
    vk_scene_stop();
    vk_target_ahead_stop();
    vk_tex_prefetch_stop();   // after the replay thread: it makes images from the prepared contents
    stats_log();
    vk_overlay_destroy();
    vk_shader_preload_stop();   // before the pipelines and the shaders go: its threads load translations
    vk_program_index_close();
    vk_pipe_destroy();
    vk_shader_destroy();
    vk_sampler_destroy();
    vk_tex_gc_destroy();
    vk_tex_destroy();
    vk_exec_destroy();
    vk_pool_destroy();
    vk_mem_destroy();
    vk_ctx_destroy();
}

// The window was closed (the present thread saw it). The run ends on a thread of its own, "vk-close": ended on the
// present thread, the end of the run would be on one of the back end's threads, which it cannot wait for or stop, and
// it would return before the pipeline cache is written (be_finish). From vk-close it waits for the GPU, stops the
// threads and writes the cache, as the end of a run from a guest thread does.
// doc: docs/dev/reference/vk-backend.md#the-end-of-a-run
static int g_close_started;
static void close_main(void *arg) {
    (void)arg;
    g_vkcfg.on_close();
}
void vk_backend_window_closed(void) {
    if (!g_vkcfg.on_close || __atomic_exchange_n(&g_close_started, 1, __ATOMIC_ACQ_REL)) return;
    PlatThread *t = plat_thread_start(close_main, NULL, 1 << 20, "vk-close");
    if (t) {
        plat_thread_detach(t);
        return;
    }
    rt_log("vk: no thread could be started for the end of the run: it ends on the present thread (the pipeline cache "
           "is not written)");
    g_vkcfg.on_close();
}

static const GfxBackend g_be = {
    .name = "vulkan",
    .device = be_device, .pool = be_pool, .map = be_map, .texview = be_texview,
    .texture_registered = be_texture_registered, .sampler = be_sampler,
    .shader = be_shader, .program = be_program, .submit = be_submit, .fence = be_fence, .completed = be_completed,
    .wait = be_wait, .released = be_released, .wait_released = be_wait_released, .present = be_present, .read_texels = be_read_texels, .write_texels = be_write_texels,
    .host_write = be_host_write, .finish = be_finish, .present_cost = vk_present_cost,
};

const GfxBackend *vk_backend_make(const VkConfig *cfg, char *why, unsigned cap) {
    g_vkcfg = *cfg;
    g_closing = 0, g_inside = 0, g_close_started = 0, g_submits = g_presents = g_bytes = 0;
    vk_trace_set(cfg->trace_frame);
    // The game looks for installed engines whatever upscaler chose: the menu offers an engine only once its own probe says
    // it runs here, and no probe holds up the start (vk-backend.md#the-upscaler-row).
    const char *up = cfg_str("upscaler");
    int menu = cfg->upscalers && !*cfg_str("replay");
    int all = menu || !strcmp(up, "auto");
    // Request the menu's optional Vulkan compute features during Setup too. The driver can key
    // its compiled code on the device features. No vendor runtime is needed to request these.
    VkCtxOptions o = {cfg->window, cfg->validation, cfg->device_index, all || !strcmp(up, "dlss"),
                      cfg->prepare_only || all || !strcmp(up, "fsr"), all || !strcmp(up, "xess"), menu};
    if (!vk_ctx_init(&o, why, cap)) return NULL;
    vk_upscale_settings();
    if (menu) {
        o.probe_dlss &= vk_upscale_allowed(g_vk.props.vendorID, "dlss");
        o.probe_fsr &= vk_upscale_allowed(g_vk.props.vendorID, "fsr");
        o.probe_xess &= vk_upscale_allowed(g_vk.props.vendorID, "xess");
        if (!vk_upscale_allowed(g_vk.props.vendorID, up)) {
            rt_log("vk: saved upscaler '%s' belongs to another GPU, using game", up);
            up = "game";
        }
    }
    if (!strcmp(up, "auto")) {
        up = vk_upscale_auto(g_vk.props.vendorID);
        rt_log("vk: automatic upscaler candidate %s", up);
    }
    vk_mem_account_start(), vk_tex_account_start(), vk_pool_account_start();
    vk_program_index_open(cfg->shader_dirs);
    vk_shader_preload_start();   // the translations loaded on background threads, while the cache is read and the game boots
    vk_pipe_cache_load();

    vk_tex_gc_start();
    vk_tex_prefetch_start();
    vk_target_ahead_start();
    // NVN's own defaults (a device's modes start at zero: lower-left origin, depth -1..1) until the front end, or a
    // capture's DEVICE record, says what the game set; a version-1 capture has none.
    be_device(&(GfxDevice){0, NVN_DEPTH_MODE_NEAR_IS_MINUS_W, NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT});
    if (!vk_sync_start()) {
        vk_dlss_stop();
        snprintf(why, cap, "the back end's threads could not be started");
        return NULL;
    }
    VkPresentOptions po = {cfg->window && g_vk.caps.swapchain, cfg->present_mode, cfg->shots, cfg->shot_dir,
                           cfg->shot_prefix, cfg->fullscreen};
    if (!vk_present_init(&po)) {
        vk_dlss_stop();
        snprintf(why, cap, "the present thread could not be started");
        return NULL;
    }
    if (o.probe_dlss) vk_dlss_start();   // the probes, on their own threads
    if (o.probe_fsr && !cfg->prepare_only) vk_fsr_start();
    if (o.probe_xess) vk_xess_start();
    vk_temporal_start(log_path(), (uint64_t)cfg_int("vk-temporal-facts"), (uint64_t)cfg_int("vk-temporal-frames"));
    vk_view_start(up);
    vk_scene_start();   // after the provider: it asks whether one evaluates the scene
    int vectors = cfg->prepare_only || vk_view_at_scene() || vk_scene_debug();
    if (vectors) vk_motion_start();
    if (cfg_bool("vk-prewarm")) {
        vk_post_warm(vectors);
        vk_prewarm_start();   // may also supply motion candidates
    }
    rt_log("vk: back end ready on %s (%s), %s, present-mode %s", g_vk.props.deviceName, g_vk.driver.driverInfo,
           po.window ? "windowed" : "off-screen", vk_present_want_name(cfg->present_mode));
    return &g_be;
}

int vk_backend_list_devices(char *why, unsigned cap) {
    VkCtxOptions o = {0, 0, -1};
    if (!vk_ctx_init(&o, why, cap)) return -1;
    int n = vk_ctx_list_devices();
    vk_ctx_destroy();
    return n;
}
