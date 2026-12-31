// Resolve each verified view while the linear image is still the game's source of light.
// doc: docs/dev/reference/vk-backend.md#the-scene-producer
#include <math.h>
#include <string.h>
#include "platform/platform.h"
#include "vk_post.h"
#include "vk_neural.h"
#include "vk_objects.h"
#include "vk_retire.h"
#include "vk_scene.h"
#include "vk_scale.h"
#include "vk_view_pass.h"
#include "temporal/camera_vectors_spv.h"

typedef struct {
    int32_t origin[2], size[2];
    float jitter[2], range[2], clear;
    int32_t minus_one, reset, objects, debug, pad, source[2];
} MotionPush;
_Static_assert(sizeof(MotionPush) == 64 && sizeof(CameraReprojection) == 112, "camera_vectors.comp ABI");

typedef struct {
    VkPostImage color, depth, motion, output;
    VkBuf packed;
    VkExtent2D render, display;
    uint64_t submission, last_ns;
} Targets;
static Targets views[SCENE_VIEWS];
static struct {
    VkDescriptorSetLayout bindings;
    VkPipelineLayout layout;
    VkPipeline program;
    VkSampler nearest;
    int attempted;
} vectors;

static const VkDescriptorType types[] = {
    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
};
enum { BINDINGS = sizeof types / sizeof *types };

int vk_scene_gpu_prepare(void) {
    if (vectors.attempted) return vectors.program != VK_NULL_HANDLE;
    vectors.attempted = 1;
    VkDescriptorSetLayoutBinding bindings[BINDINGS];
    for (unsigned i = 0; i < BINDINGS; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo descriptors = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = BINDINGS, .pBindings = bindings};
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(MotionPush)};
    VkPipelineLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
        .pSetLayouts = &vectors.bindings, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    VkSamplerCreateInfo point = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .minFilter = VK_FILTER_NEAREST, .magFilter = VK_FILTER_NEAREST};
    if (!g_vk.caps.feat.shaderStorageImageExtendedFormats ||
        vkCreateSampler(g_vk.dev, &point, NULL, &vectors.nearest) != VK_SUCCESS ||
        vkCreateDescriptorSetLayout(g_vk.dev, &descriptors, NULL, &vectors.bindings) != VK_SUCCESS ||
        vkCreatePipelineLayout(g_vk.dev, &layout, NULL, &vectors.layout) != VK_SUCCESS) return 0;
    vectors.program = vk_post_compute(vectors.layout, CAMERA_VECTORS_SPV, sizeof CAMERA_VECTORS_SPV);
    return vectors.program != VK_NULL_HANDLE;
}

// The last job that used the targets goes on with them; they are destroyed once it completed (vk_retire.c).
static void release(Targets *t) {
    uint64_t job = t->submission;
    vk_retire_image(&t->color, job);
    vk_retire_image(&t->motion, job);
    vk_retire_image(&t->depth, job);
    vk_retire_image(&t->output, job);
    vk_retire_buffer(&t->packed, job);
    *t = (Targets){0};
}

void vk_scene_gpu_release(unsigned index) {
    if (views[index].render.width) release(&views[index]);
    vk_neural_release(index);
}

static int allocate(VkRec *r, Targets *t, VkExtent2D render, VkExtent2D display) {
    if (!memcmp(&t->render, &render, sizeof render) && !memcmp(&t->display, &display, sizeof display)) return 1;
    if (t->submission && t->submission == r->job->seq) return 0;
    release(t);
    uint32_t w = render.width, h = render.height;
    VkImageUsageFlags rw = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    VkImageUsageFlags depth = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    VkDeviceSize bytes = (VkDeviceSize)w * h * sizeof(float);
    if (bytes > g_vk.props.limits.maxStorageBufferRange ||
        !vk_post_make(&t->color, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, rw) ||
        !vk_post_make(&t->motion, w, h, VK_FORMAT_R16G16_SFLOAT, rw | VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !vk_post_make(&t->depth, w, h, VK_FORMAT_D32_SFLOAT, depth) ||
        !vk_post_make(&t->output, display.width, display.height, vk_view_scene_format(), rw) ||
        !vk_buf_make(&t->packed, bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "scene depth")) {
        release(t);
        vk_exec_once("scene targets", "vk scene: failed to allocate %ux%u temporal inputs", w, h);
        return 0;
    }
    t->render = render, t->display = display;
    vk_post_start(r->cb, t->color.img, VK_IMAGE_ASPECT_COLOR_BIT);
    vk_post_start(r->cb, t->motion.img, VK_IMAGE_ASPECT_COLOR_BIT);
    vk_post_start(r->cb, t->depth.img, VK_IMAGE_ASPECT_DEPTH_BIT);
    vk_post_start(r->cb, t->output.img, VK_IMAGE_ASPECT_COLOR_BIT);
    rt_log("vk scene: view %u: linear %ux%u, D32 depth, RG16F vectors -> %ux%u before tone mapping",
           (unsigned)(t - views), w, h, display.width, display.height);
    return 1;
}

static ViewSurface surface(VkPostImage p, VkFormat fmt, VkExtent2D size) {
    VkImageAspectFlags aspect = fmt == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    return (ViewSurface){.image = p.img, .format = fmt, .extent = size, .rect = {{0, 0}, size}, .aspect = aspect,
                         .view = p.view, .whole_image = 1};
}

// doc: docs/dev/reference/vk-backend.md#camera-mathematics
static void prepare(VkRec *r, const Targets *t, const SceneEval *e, VkImageView depth, VkImageView objects, int ready) {
    const SceneFrame *f = e->frame;
    CameraReprojection map = {0};
    if (e->previous) camera_reprojection(e->previous, &f->camera, &map);
    VkDescriptorBufferInfo matrices = {.range = sizeof map};
    VkDeviceSize align = g_vk.props.limits.minUniformBufferOffsetAlignment;
    memcpy(vk_arena_get(r->job->arena, sizeof map, align, &matrices.buffer, &matrices.offset), &map, sizeof map);
    VkDescriptorBufferInfo packed = {t->packed.buf, 0, t->packed.size};
    VkDescriptorImageInfo images[BINDINGS] = {
        [0] = {vectors.nearest, depth, VK_IMAGE_LAYOUT_GENERAL},
        [1] = {VK_NULL_HANDLE, t->motion.view, VK_IMAGE_LAYOUT_GENERAL},
        [3] = {vectors.nearest, vk_scale_light(f->color.view), VK_IMAGE_LAYOUT_GENERAL},
        [4] = {VK_NULL_HANDLE, t->color.view, VK_IMAGE_LAYOUT_GENERAL},
        [6] = {vectors.nearest, objects, VK_IMAGE_LAYOUT_GENERAL},
    };
    VkDescriptorSet set = vk_job_descriptor_set(r->job, vectors.bindings);
    VkWriteDescriptorSet writes[BINDINGS];
    for (unsigned i = 0; i < BINDINGS; i++)
        writes[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .dstBinding = i, .descriptorCount = 1, .descriptorType = types[i], .pImageInfo = &images[i],
            .pBufferInfo = i == 2 ? &matrices : &packed};
    vkUpdateDescriptorSets(g_vk.dev, BINDINGS, writes, 0, NULL);
    uint32_t w = t->render.width, h = t->render.height;
    VkExtent2D src = f->scaled ? f->render : f->color.rect.extent;
    MotionPush push = {{f->depth.rect.offset.x, f->depth.rect.offset.y}, {(int)w, f->viewport.height < 0 ? -(int)h : (int)h},
                       {f->jitter.pixels[0], f->jitter.pixels[1]}, {f->viewport.minDepth, f->viewport.maxDepth},
                       f->clear, f->depth_state.clip_minus_one, e->cut != VIEW_CONTINUOUS, ready, vk_scene_debug(), 0,
                       {(int)src.width, (int)src.height}};
    vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_COMPUTE, vectors.program);
    vkCmdBindDescriptorSets(r->cb, VK_PIPELINE_BIND_POINT_COMPUTE, vectors.layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(r->cb, vectors.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
    vkCmdDispatch(r->cb, (w + 7) / 8, (h + 7) / 8, 1);
    vk_exec_barrier(r->cb);
    // Vulkan storage images cannot write D32. The copy preserves the sampled float, with no stencil alias.
    VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vkCmdCopyBufferToImage(r->cb, t->packed.buf, t->depth.img, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    vk_exec_barrier(r->cb);
}

static ViewInput inputs(Targets *t, const SceneEval *e) {
    const SceneFrame *f = e->frame;
    const TemporalCamera *c = &f->camera;
    VkExtent2D render = t->render;
    uint64_t now = plat_now_ns();
    float ms = t->last_ns && now > t->last_ns && e->cut == VIEW_CONTINUOUS ?
        fminf(250, (float)(now - t->last_ns) * 1e-6f) : 1000.0f / 60;
    t->last_ns = now;
    return (ViewInput){
        .color = surface(t->color, VK_FORMAT_R16G16B16A16_SFLOAT, render),
        .depth = surface(t->depth, VK_FORMAT_D32_SFLOAT, render),
        .output = surface(t->output, vk_view_scene_format(), t->display),
        .motion = surface(t->motion, VK_FORMAT_R16G16_SFLOAT, render),
        .planes = isinf(c->far_plane) ? VIEW_INFINITE_FAR : VIEW_FINITE_FAR,
        .near_plane = (float)c->near_plane, .far_plane = (float)c->far_plane,
        .vertical_fov = (float)c->vertical_fov, .meters_per_unit = 1, .delta_ms = ms,
        .motion_convention = VIEW_CURRENT_TO_PREVIOUS, .motion_scale = {1, 1},
        .jitter_known = 1, .jitter = {f->jitter.pixels[0], f->jitter.pixels[1]},
        .exposure_mode = VIEW_AUTO_EXPOSURE, .pre_exposure = 1, .storage_output = 1, .domain = VIEW_LINEAR,
        .family = VIEW_SCENE, .camera = e->camera_token, .cut = e->cut, .submission = e->submission,
        .depth_direction = c->near_at_zero ? VIEW_NEAR_AT_ZERO : VIEW_NEAR_AT_ONE,
        .depth_compare = (VkCompareOp)c->depth.compare, .min_depth = c->depth.min_depth, .max_depth = c->depth.max_depth,
        .clip_minus_one = c->depth.clip_minus_one,
    };
}

// Draw through the actual attachment view. Its backing allocation may have been created as an RGBA8 alias.
static int publish(VkRec *r, const ViewSurface *source, const ViewSurface *scene) {
    VkTexView src = {.view = source->view, .image = source->image, .format = source->format,
        .aspect = source->aspect, .width = source->extent.width, .height = source->extent.height,
        .copy_2d = VK_IMAGE_USAGE_SAMPLED_BIT};
    VkTexView dst = {.view = scene->view, .image = scene->image, .format = scene->format,
        .aspect = scene->aspect, .width = scene->extent.width, .height = scene->extent.height,
        .base_level = scene->mip, .base_layer = scene->layer, .copy_2d = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
    VkOffset3D begin = {scene->rect.offset.x, scene->rect.offset.y, 0};
    VkOffset3D end = {begin.x + (int)scene->rect.extent.width, begin.y + (int)scene->rect.extent.height, 1};
    VkImageBlit b = {{source->aspect, 0, 0, 1}, {{0}, {(int)src.width, (int)src.height, 1}},
                     {scene->aspect, scene->mip, scene->layer, 1}, {begin, end}};
    VkFilter filter = src.width == scene->rect.extent.width ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    int ok = vk_blit_r11(r, &src, &dst, &b, filter);
    vk_exec_barrier(r->cb);
    return ok;
}

// doc: docs/dev/reference/vk-backend.md#the-scene-producer
void vk_scene_gpu_fallback(VkRec *r, const SceneFrame *f) {
    // Reduced attachments may be live even when depth lookup, motion or target allocation fails.
    // Restore both colour and depth before the original reader can access either.
    ViewSurface source;
    if (!f->scaled || !vk_scale_output(&source)) return;
    vk_exec_end_pass(r);
    vk_exec_barrier(r->cb);
    vk_scale_finish(r, f);
    publish(r, &source, &f->color);
    vk_exec_invalidate_graphics(r);
}

// doc: docs/dev/reference/vk-backend.md#the-scene-producer
int vk_scene_gpu_evaluate(VkRec *r, const SceneEval *e) {
    const SceneFrame *f = e->frame;
    Targets *t = &views[f->index];
    // A warm-up frame with an outstanding solid variant keeps the full, unjittered original.
    // On a continuous jittered frame an unseen object has no previous pose and uses camera motion.
    if (!f->jittered && vk_objects_waiting()) goto unavailable;
    if ((!vk_view_at_scene() && !vk_scene_debug()) || !f->render.width || !f->render.height) goto unavailable;
    VkExtent2D display = f->color.rect.extent;
    if (f->color.format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !f->color.view ||
        f->color.rect.offset.x < 0 || f->color.rect.offset.y < 0 ||
        (uint64_t)f->color.rect.offset.x + display.width > f->color.extent.width ||
        (uint64_t)f->color.rect.offset.y + display.height > f->color.extent.height) {
        vk_exec_once("scene format", "vk scene: expected a linear R11G11B10F view, got format %d", f->color.format);
        goto unavailable;
    }
    const VkTexView *z = vk_tex_view(f->depth_id, "sampler2D", "scene reprojection");
    if (!z || z->image != f->depth.image || z->aspect != VK_IMAGE_ASPECT_DEPTH_BIT || z->levels != 1 ||
        z->base_layer != f->depth.layer || z->base_level != f->depth.mip) {
        vk_exec_once("scene depth", "vk scene: scene depth has no matching sampled view");
        goto unavailable;
    }
    vk_post_join();
    if (!vk_scene_gpu_prepare()) {
        vk_exec_once("scene vectors", "vk scene: RG16F camera pipeline unavailable");
        goto unavailable;
    }
    vk_exec_end_pass(r);
    if (!allocate(r, t, f->render, display)) goto unavailable;
    t->submission = r->job->seq;
    vk_exec_barrier(r->cb);
    int ready;
    VkImageView objects = vk_objects_vectors(r, f->scaled ? f->render : f->depth.extent, &ready);
    if (!objects) goto unavailable;
    prepare(r, t, e, vk_scale_sample(z), objects, ready);
    vk_scale_finish(r, f);
    ViewInput view = inputs(t, e);
    if (vk_scene_debug()) return publish(r, &view.color, &f->color);
    int ok = vk_view_scene(r->cb, &view);
    vk_exec_barrier(r->cb);
    const ViewSurface *neural = ok ? vk_neural_draw(r, &view) : NULL;   // DLSS 5, when it is on
    vk_exec_invalidate_graphics(r);
    vk_exec_barrier(r->cb);
    if (ok && publish(r, neural ? neural : &view.output, &f->color)) return 1;
    if (f->scaled) publish(r, &view.color, &f->color);
    return 0;

unavailable:
    vk_scene_gpu_fallback(r, f);
    return 0;
}

void vk_scene_gpu_stop(void) {
    vk_neural_stop();
    if (!vectors.attempted) return;
    for (unsigned i = 0; i < SCENE_VIEWS; i++) release(&views[i]);
    vkDestroyPipeline(g_vk.dev, vectors.program, NULL);
    vkDestroyPipelineLayout(g_vk.dev, vectors.layout, NULL);
    vkDestroyDescriptorSetLayout(g_vk.dev, vectors.bindings, NULL);
    vkDestroySampler(g_vk.dev, vectors.nearest, NULL);
    memset(&vectors, 0, sizeof vectors);
}
