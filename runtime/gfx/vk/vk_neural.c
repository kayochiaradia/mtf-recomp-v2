// DLSS 5 over the finished 3D scene: our inputs at the model's size, NGX feature 18, our composition of its edit.
// doc: docs/dev/reference/neural-rendering.md
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "platform/plat_ngx.h"
#include "vk_dlss_internal.h"
#include "neural/programs.h"
#include "vk_neural.h"
#include "vk_post.h"
#include "vk_record.h"
#include "vk_scene.h"
#include "vk_vendor_lib.h"

#define FILE_NAME "nvngx_dlssnr.dll"
static const uint64_t MS = 1000000;
// A dragged slider makes one model, not one per step; an unused model gives its memory back.
enum { SETTLE_MS = 350, REMAKE_MS = 2000, KEEP_OFF_MS = 2000 };

// ---- the settings: any thread writes, the replay thread takes a copy a frame
enum { ON, RESOLUTION, STYLE, DETAIL, COLOUR, INTENSITY, STRUCTURE, TONE, SKIN, SKIN_MASK, GUARD, SETTINGS };
static const char *const KEYS[SETTINGS] = {
    "dlss5", "dlss5-resolution", "dlss5-style", "dlss5-detail", "dlss5-colour", "dlss5-intensity", "dlss5-structure",
    "dlss5-tone", "dlss5-skin", "dlss5-skin-mask", "dlss5-guard"};
static const char *const STYLES[] = {"standard", "natural", "cinematic"};   // DLSSNR.Style 0, 1, 2
static int g_set[SETTINGS];
static enum { CHECK_OFF, CHECK_IDENTITY, CHECK_FLAT } g_check;   // the model's place taken
static enum { LOOK_PICTURE, LOOK_INPUT, LOOK_ANSWER, LOOK_MOTION, LOOK_EDIT, LOOK_STRIPES, LOOK_COMPARE } g_look;

static int number(int i, const char *v) {
    if (i != STYLE) return (int)strtol(v, NULL, 0);
    for (int s = 0; s < 3; s++)
        if (!strcmp(v, STYLES[s])) return s;
    return 0;
}

static void changed(void *ctx, const char *key, const char *v) {
    (void)key;
    int i = (int)(uintptr_t)ctx;
    __atomic_store_n(&g_set[i], number(i, v), __ATOMIC_RELAXED);
}

static int available_cap(void *ctx) { (void)ctx; return vk_neural_available(); }

void vk_neural_settings(void) {
    for (int i = 0; i < SETTINGS; i++) {
        int v = i == STYLE ? number(i, cfg_str(KEYS[i])) : i == ON || i == SKIN_MASK ? cfg_bool(KEYS[i]) : (int)cfg_int(KEYS[i]);
        __atomic_store_n(&g_set[i], v, __ATOMIC_RELAXED);
        cfg_watch(KEYS[i], changed, (void *)(uintptr_t)i);
    }
    const char *check = cfg_str("vk-neural-check");
    g_check = !strcmp(check, "identity") ? CHECK_IDENTITY : !strcmp(check, "flat") ? CHECK_FLAT : CHECK_OFF;
    g_look = !strcmp(check, "input") ? LOOK_INPUT : !strcmp(check, "answer") ? LOOK_ANSWER : !strcmp(check, "motion") ? LOOK_MOTION :
             !strcmp(check, "edit") ? LOOK_EDIT : !strcmp(check, "stripes") ? LOOK_STRIPES :
             !strcmp(check, "compare") ? LOOK_COMPARE : LOOK_PICTURE;
    cfg_capability_provide(CFG_CAP_DLSS5, available_cap, NULL);
}

// ---- the player's file and NVIDIA's answer
static int g_available, g_drawn;

const wchar_t *vk_neural_folder(void) {
    static wchar_t folder[2048];
    char path[2200];
    if (!vk_vendor_find(path, sizeof path, FILE_NAME, NULL)) return NULL;
    path[strlen(path) - strlen(FILE_NAME)] = 0;
    return plat_ngx_directory(path, folder, sizeof folder / sizeof *folder) ? folder : NULL;
}

// doc: docs/dev/reference/neural-rendering.md#when-it-runs
void vk_neural_probe(const NgxParams *caps) {
    int available = 0, result = 0, update = 0;
    if (!vk_neural_folder()) {
        rt_log("dlss5: " FILE_NAME " is not in vendor-libs: no DLSS 5 rows");
        return;
    }
    ngx_read_int(caps, "DLSSNR.Available", &available);
    ngx_read_int(caps, "DLSSNR.FeatureInitResult", &result);
    ngx_read_int(caps, "DLSSNR.NeedsUpdatedDriver", &update);
    if (available) rt_log("dlss5: the model can run here");
    else rt_log("dlss5: NGX does not offer the model: %s (%#x)", update ? "driver out of date" :
                (unsigned)result == 0xbad00001 ? "this GPU does not run NVIDIA's file" : "no reason given", (unsigned)result);
    __atomic_store_n(&g_available, available != 0, __ATOMIC_RELEASE);
}

int vk_neural_available(void) { return __atomic_load_n(&g_available, __ATOMIC_ACQUIRE) || g_check; }
int vk_neural_drawn(void) { return __atomic_load_n(&g_drawn, __ATOMIC_RELAXED); }

// ---- the programs
typedef struct {
    int32_t size[2];
    float motion[2], detail, colour, guard;
    int32_t flip, look, pad[3];
} Push;
_Static_assert(sizeof(Push) == 48, "neural.comp ABI");
enum { SAMPLED = 3, STORED = 3, BINDINGS = SAMPLED + STORED };
static struct {
    VkDescriptorSetLayout bindings;
    VkPipelineLayout layout;
    VkPipeline prepare, compose;
    VkSampler linear;
    int attempted;
} g;

static int programs(void) {
    if (g.attempted) return g.compose != VK_NULL_HANDLE;
    g.attempted = 1;
    VkDescriptorSetLayoutBinding b[BINDINGS];
    for (unsigned i = 0; i < BINDINGS; i++)
        b[i] = (VkDescriptorSetLayoutBinding){i, i < SAMPLED ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                             : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                              1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = BINDINGS, .pBindings = b};
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
        .pSetLayouts = &g.bindings, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .minFilter = VK_FILTER_LINEAR,
        .magFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (!g_vk.caps.feat.shaderStorageImageExtendedFormats ||
        vkCreateDescriptorSetLayout(g_vk.dev, &di, NULL, &g.bindings) != VK_SUCCESS ||
        vkCreatePipelineLayout(g_vk.dev, &li, NULL, &g.layout) != VK_SUCCESS ||
        vkCreateSampler(g_vk.dev, &si, NULL, &g.linear) != VK_SUCCESS) return 0;
    g.prepare = vk_post_compute(g.layout, neural_prepare, sizeof neural_prepare);
    if (g.prepare) g.compose = vk_post_compute(g.layout, neural_compose, sizeof neural_compose);
    return g.compose != VK_NULL_HANDLE;
}

static void pass(VkRec *r, VkPipeline program, const VkImageView in[SAMPLED], const VkImageView out[STORED], const Push *push) {
    VkDescriptorSet set = vk_job_descriptor_set(r->job, g.bindings);
    VkDescriptorImageInfo image[BINDINGS];
    VkWriteDescriptorSet w[BINDINGS];
    for (unsigned i = 0; i < BINDINGS; i++) {
        int sampled = i < SAMPLED;
        image[i] = (VkDescriptorImageInfo){sampled ? g.linear : VK_NULL_HANDLE, sampled ? in[i] : out[i - SAMPLED],
                                           VK_IMAGE_LAYOUT_GENERAL};
        w[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = i,
            .descriptorCount = 1, .descriptorType = sampled ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                            : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &image[i]};
    }
    vkUpdateDescriptorSets(g_vk.dev, BINDINGS, w, 0, NULL);
    vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_COMPUTE, program);
    vkCmdBindDescriptorSets(r->cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(r->cb, g.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof *push, push);
    vkCmdDispatch(r->cb, ((uint32_t)push->size[0] + 7) / 8, ((uint32_t)push->size[1] + 7) / 8, 1);
    vk_exec_barrier(r->cb);
}

// ---- one model: its NGX feature, the images at its size and the composed picture
typedef struct {
    VkExtent2D display;
    NeuralMake model;
} Key;
typedef struct {
    ViewRetired retired;   // first: vk_view_collect
    Key key;
    NgxParams *params;
    NgxHandle *feature;
    VkPostImage proxy, depth, motion, result, picture;
    ViewSurface shown;
    uint64_t submission;
    int reset;
} Model;
// The model remembers the pictures before: each view of split screen has its own.
typedef struct {
    Model *model;
    Key asked;
    uint64_t asked_ns, made_ns;
} Slot;
static Slot g_slot[SCENE_VIEWS];
static ViewRetired *g_retired;
static uint64_t g_off_ns;
static int g_refused;

static void dispose(ViewRetired *node) {
    Model *m = (Model *)node;
    if (m->feature) vk_dlss_api()->release(m->feature);
    if (m->params) vk_dlss_api()->dispose(m->params);
    VkPostImage *images[] = {&m->proxy, &m->depth, &m->motion, &m->result, &m->picture};
    for (unsigned i = 0; i < sizeof images / sizeof *images; i++)
        if (images[i]->img) vk_post_free(images[i]);
    free(m);
}

static void retire(Slot *slot) {
    if (slot->model) vk_view_retire(&g_retired, &slot->model->retired, slot->model->submission);
    slot->model = NULL;
}

static void retire_all(void) {
    for (unsigned i = 0; i < SCENE_VIEWS; i++) retire(&g_slot[i]);
}

void vk_neural_release(unsigned index) { retire(&g_slot[index]); }

static void collect(uint64_t completed) {
    if (!g_retired) return;
    vk_dlss_lock();
    vk_view_collect(&g_retired, completed, dispose);
    vk_dlss_unlock();
}

static const ViewSurface *refuse(const char *what, NgxResult result) {
    rt_log("dlss5: %s (%#x): the upscaler's picture is kept; turn DLSS 5 off and on to try again", what, result);
    g_refused = 1;
    retire_all();
    return NULL;
}

static int make_images(Model *m, VkCommandBuffer cb) {
    VkImageUsageFlags rw = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                           VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkExtent2D s = m->key.model.size, d = m->key.display;
    if (!vk_post_make(&m->proxy, s.width, s.height, VK_FORMAT_R16G16B16A16_SFLOAT, rw) ||
        !vk_post_make(&m->depth, s.width, s.height, VK_FORMAT_R32_SFLOAT, rw) ||
        !vk_post_make(&m->motion, s.width, s.height, VK_FORMAT_R16G16_SFLOAT, rw) ||
        !vk_post_make(&m->result, s.width, s.height, VK_FORMAT_R16G16B16A16_SFLOAT, rw) ||
        !vk_post_make(&m->picture, d.width, d.height, VK_FORMAT_R16G16B16A16_SFLOAT, rw)) return 0;
    VkImage all[] = {m->proxy.img, m->depth.img, m->motion.img, m->result.img, m->picture.img};
    for (unsigned i = 0; i < 5; i++) vk_post_start(cb, all[i], VK_IMAGE_ASPECT_COLOR_BIT);
    m->shown = (ViewSurface){.image = m->picture.img, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .extent = d,
                             .rect = {{0, 0}, d}, .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .view = m->picture.view,
                             .whole_image = 1};
    return 1;
}

static NgxImage image(const VkPostImage *i, VkFormat format, VkExtent2D size, bool writable) {
    return (NgxImage){i->view, i->img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, format, size.width, size.height, 0, writable};
}

static NgxResult run(Model *m, VkCommandBuffer cb) {
    VkExtent2D s = m->key.model.size;
    NgxImage images[NEURAL_IMAGES] = {
        [NEURAL_COLOR] = image(&m->proxy, VK_FORMAT_R16G16B16A16_SFLOAT, s, false),
        [NEURAL_DEPTH] = image(&m->depth, VK_FORMAT_R32_SFLOAT, s, false),
        [NEURAL_MOTION] = image(&m->motion, VK_FORMAT_R16G16_SFLOAT, s, false),
        [NEURAL_OUTPUT] = image(&m->result, VK_FORMAT_R16G16B16A16_SFLOAT, s, true)};
    return vk_neural_ngx_run(vk_dlss_api(), cb, m->params, m->feature, images, m->reset);
}

// vk-neural-check: the model's place taken by a copy of its input, or by one grey, to see our two passes without it.
static void stand_in(Model *m, VkCommandBuffer cb) {
    VkExtent3D size = {m->key.model.size.width, m->key.model.size.height, 1};
    VkImageSubresourceLayers layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkImageCopy c = {layer, {0}, layer, {0}, size};
    VkClearColorValue grey = {{0.5f, 0.5f, 0.5f, 1}};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (g_check == CHECK_FLAT) vkCmdClearColorImage(cb, m->result.img, VK_IMAGE_LAYOUT_GENERAL, &grey, 1, &all);
    else vkCmdCopyImage(cb, m->proxy.img, VK_IMAGE_LAYOUT_GENERAL, m->result.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
}

static int same(VkExtent2D a, VkExtent2D b) { return a.width == b.width && a.height == b.height; }

// The model for these settings. While a slider still moves, or just after one was made, the one there goes on; a new
// output size cannot wait. NULL: none could be made (said once).
static Model *model(VkRec *r, Slot *slot, const Key *want, uint64_t now) {
    if (memcmp(&slot->asked, want, sizeof *want)) slot->asked = *want, slot->asked_ns = now;
    if (slot->model && !memcmp(&slot->model->key, want, sizeof *want)) return slot->model;
    if (slot->model && same(slot->model->key.display, want->display) &&
        (now - slot->asked_ns < SETTLE_MS * MS || now - slot->made_ns < REMAKE_MS * MS)) return slot->model;
    retire(slot);
    Model *m = calloc(1, sizeof *m);
    if (!m) { refuse("out of memory", 0); return NULL; }
    m->key = *want, m->submission = r->job->seq, m->reset = 1;
    slot->model = m, slot->made_ns = now;
    if (!make_images(m, r->cb)) { refuse("no memory for its images", 0); return NULL; }
    if (!g_check) {
        vk_dlss_lock();
        vk_record_hold(r->cb);   // as in vk_neural_draw
        NgxResult result = vk_neural_ngx_make(vk_dlss_api(), r->cb, &m->key.model, &m->params, &m->feature);
        vk_record_release(r->cb);
        vk_dlss_unlock();
        vk_exec_barrier(r->cb);
        if (result != NGX_SUCCESS || !m->feature) { refuse("the model could not be made", result); return NULL; }
    }
    rt_log("dlss5: %s at %ux%u for %ux%u, style %s, made in %.1f ms", g_check ? "check pass" : "model", want->model.size.width,
           want->model.size.height, want->display.width, want->display.height, STYLES[want->model.style], (plat_now_ns() - now) / 1e6);
    return m;
}

// Its GPU time for the performance monitor: a pair of timestamps a run, read when its slot of the ring comes again.
enum { TIMED = 8 };
static struct {
    VkQueryPool pool;
    uint64_t runs;
    float ms;    // atomic: the mean, following a change within about ten runs
} g_time = {.ms = -1};

float vk_neural_ms(void) {
    float ms;
    __atomic_load(&g_time.ms, &ms, __ATOMIC_RELAXED);
    return vk_neural_drawn() ? ms : -1;
}

static void time_begin(VkCommandBuffer cb) {
    if (!g_time.pool && !(g_time.pool = vk_gputime_pool_of(2 * TIMED))) return;
    uint32_t q = (uint32_t)(g_time.runs % TIMED) * 2;
    uint64_t t[2];
    if (g_time.runs >= TIMED &&
        vkGetQueryPoolResults(g_vk.dev, g_time.pool, q, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        float was = g_time.ms, now = (float)vk_gputime_ms(t[0], t[1]);
        now = was < 0 ? now : was + (now - was) * 0.1f;
        __atomic_store(&g_time.ms, &now, __ATOMIC_RELAXED);
    }
    vkCmdResetQueryPool(cb, g_time.pool, q, 2);
    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_time.pool, q);
}

static void time_end(VkCommandBuffer cb) {
    if (g_time.pool) vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_time.pool, (uint32_t)(g_time.runs++ % TIMED) * 2 + 1);
}

// doc: docs/dev/reference/neural-rendering.md
const ViewSurface *vk_neural_draw(VkRec *r, const ViewInput *v) {
    __atomic_store_n(&g_drawn, 0, __ATOMIC_RELAXED);
    collect(vk_sync_completed());
    int s[SETTINGS];
    for (int i = 0; i < SETTINGS; i++) s[i] = __atomic_load_n(&g_set[i], __ATOMIC_RELAXED);
    uint64_t now = plat_now_ns();
    if (!s[ON]) {
        g_refused = 0;
        if (!g_off_ns) g_off_ns = now;
        if (now - g_off_ns > KEEP_OFF_MS * MS) retire_all();
        for (unsigned i = 0; i < SCENE_VIEWS; i++)
            if (g_slot[i].model) g_slot[i].model->reset = 1;
        return NULL;
    }
    g_off_ns = 0;
    if (g_refused || !vk_neural_available() || (!g_check && !vk_dlss_ready())) return NULL;
    if (!programs()) return refuse("its passes need storage formats this GPU lacks", 0);
    VkExtent2D display = v->output.rect.extent, render = v->motion.rect.extent;
    Key want;
    memset(&want, 0, sizeof want);
    want.display = display;
    want.model = (NeuralMake){vk_neural_size(display, s[RESOLUTION]), s[STYLE], s[INTENSITY], s[STRUCTURE], s[TONE],
                              s[SKIN], s[SKIN_MASK]};
    Model *m = model(r, &g_slot[vk_scene_view_index(v->camera)], &want, now);
    if (!m) return NULL;
    m->submission = r->job->seq;
    if (v->cut != VIEW_CONTINUOUS) m->reset = 1;
    VkExtent2D size = m->key.model.size;
    Push push = {{(int)size.width, (int)size.height},
                 {(float)size.width / (float)render.width, (float)size.height / (float)render.height},
                 (float)s[DETAIL] / 100, (float)s[COLOUR] / 100, (float)s[GUARD] / 100,
                 v->depth_direction == VIEW_NEAR_AT_ONE, g_look, {0}};
    time_begin(r->cb);
    pass(r, g.prepare, (VkImageView[]){v->output.view, v->depth.view, v->motion.view},
         (VkImageView[]){m->proxy.view, m->depth.view, m->motion.view}, &push);
    if (g_check) stand_in(m, r->cb);
    else {
        // NGX records with entry points of its own: without the hold its work went into the buffer before our prepare
        // pass, still queued for the recorder thread, and the model read the frame before (the trails of 2026-12-23).
        vk_dlss_lock();
        vk_record_hold(r->cb);
        NgxResult result = run(m, r->cb);
        vk_record_release(r->cb);
        vk_dlss_unlock();
        if (result != NGX_SUCCESS) return refuse("the model did not run", result);
    }
    m->reset = 0;
    vk_exec_barrier(r->cb);
    push.size[0] = (int)display.width, push.size[1] = (int)display.height;
    pass(r, g.compose, (VkImageView[]){v->output.view, g_look == LOOK_MOTION ? m->motion.view : m->proxy.view, m->result.view},
         (VkImageView[]){m->picture.view, m->picture.view, m->picture.view}, &push);
    time_end(r->cb);
    __atomic_store_n(&g_drawn, 1, __ATOMIC_RELAXED);
    return &m->shown;
}

void vk_neural_stop(void) {
    retire_all();
    collect(UINT64_MAX);
    __atomic_store_n(&g_available, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_drawn, 0, __ATOMIC_RELAXED);
    if (g_time.pool) vkDestroyQueryPool(g_vk.dev, g_time.pool, NULL);
    g_time.pool = VK_NULL_HANDLE, g_time.runs = 0, g_time.ms = -1;
    if (g.attempted) {
        vkDestroyPipeline(g_vk.dev, g.prepare, NULL);
        vkDestroyPipeline(g_vk.dev, g.compose, NULL);
        vkDestroyPipelineLayout(g_vk.dev, g.layout, NULL);
        vkDestroyDescriptorSetLayout(g_vk.dev, g.bindings, NULL);
        vkDestroySampler(g_vk.dev, g.linear, NULL);
    }
    memset(&g, 0, sizeof g);
    memset(g_slot, 0, sizeof g_slot);
    g_off_ns = 0, g_refused = 0;
}
