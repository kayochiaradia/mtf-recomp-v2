// The overlay drawn by Vulkan: GfxOverlay's implementation (gfx/backend/gfx_overlay.h). doc: docs/dev/reference/ui.md#the-vulkan-overlay
//
// The menu's thread hands a list to show(), which copies it into a mailbox of three copies and returns; the present
// thread, after the game's picture is scaled into the swapchain image, takes the newest copy (one atomic load when
// nothing changed: a closed menu costs that and no more), uploads the texture rows it carries, and draws it with a
// pipeline of its own: dynamic rendering onto the swapchain image (loaded, not cleared), one vertex and one index
// buffer, the glyph atlas and the image sheet, alpha blending. Everything is made on first use, on the present
// thread, which waits for its submission before the next picture, so nothing it owns is in use when it is changed.
// Plain Vulkan 1.3: no extension, no vendor path.
#include <stdlib.h>
#include <string.h>

#include "backend/gfx_overlay.h"
#include "base/log.h"
#include "vk_int.h"

// The shaders, compiled from this GLSL with glslangValidator -V --target-env vulkan1.3 (Vulkan SDK 1.4.363):
//   vertex:   layout(location = 0) in vec2 pos; layout(location = 1) in vec2 uv; layout(location = 2) in vec4 col;
//             layout(push_constant) uniform P { vec2 scale; int tex; } p;
//             layout(location = 0) out vec2 o_uv; layout(location = 1) out vec4 o_col;
//             void main() { o_uv = uv; o_col = col; gl_Position = vec4(pos * p.scale - 1.0, 0.0, 1.0); }
//   fragment: layout(set = 0, binding = 0) uniform sampler2D atlas; layout(set = 0, binding = 1) uniform sampler2D image;
//             layout(push_constant) uniform P { vec2 scale; int tex; } p;
//             layout(location = 0) in vec2 uv; layout(location = 1) in vec4 col; layout(location = 0) out vec4 o;
//             void main() { o = p.tex == 0 ? vec4(col.rgb, col.a * texture(atlas, uv).r) : col * texture(image, uv); }
static const uint32_t OV_VS[345] = {
    0x07230203, 0x00010600, 0x0008000b, 0x0000002c, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001,
    0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x000c000f, 0x00000000,
    0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000b, 0x0000000f, 0x00000011, 0x00000018, 0x0000001b,
    0x0000001f, 0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000, 0x00040005,
    0x00000009, 0x76755f6f, 0x00000000, 0x00030005, 0x0000000b, 0x00007675, 0x00040005, 0x0000000f, 0x6f635f6f,
    0x0000006c, 0x00030005, 0x00000011, 0x006c6f63, 0x00060005, 0x00000016, 0x505f6c67, 0x65567265, 0x78657472,
    0x00000000, 0x00060006, 0x00000016, 0x00000000, 0x505f6c67, 0x7469736f, 0x006e6f69, 0x00070006, 0x00000016,
    0x00000001, 0x505f6c67, 0x746e696f, 0x657a6953, 0x00000000, 0x00070006, 0x00000016, 0x00000002, 0x435f6c67,
    0x4470696c, 0x61747369, 0x0065636e, 0x00070006, 0x00000016, 0x00000003, 0x435f6c67, 0x446c6c75, 0x61747369,
    0x0065636e, 0x00030005, 0x00000018, 0x00000000, 0x00030005, 0x0000001b, 0x00736f70, 0x00030005, 0x0000001d,
    0x00000050, 0x00050006, 0x0000001d, 0x00000000, 0x6c616373, 0x00000065, 0x00040006, 0x0000001d, 0x00000001,
    0x00786574, 0x00030005, 0x0000001f, 0x00000070, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00040047,
    0x0000000b, 0x0000001e, 0x00000001, 0x00040047, 0x0000000f, 0x0000001e, 0x00000001, 0x00040047, 0x00000011,
    0x0000001e, 0x00000002, 0x00030047, 0x00000016, 0x00000002, 0x00050048, 0x00000016, 0x00000000, 0x0000000b,
    0x00000000, 0x00050048, 0x00000016, 0x00000001, 0x0000000b, 0x00000001, 0x00050048, 0x00000016, 0x00000002,
    0x0000000b, 0x00000003, 0x00050048, 0x00000016, 0x00000003, 0x0000000b, 0x00000004, 0x00040047, 0x0000001b,
    0x0000001e, 0x00000000, 0x00030047, 0x0000001d, 0x00000002, 0x00050048, 0x0000001d, 0x00000000, 0x00000023,
    0x00000000, 0x00050048, 0x0000001d, 0x00000001, 0x00000023, 0x00000008, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000002,
    0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008, 0x00000009, 0x00000003, 0x00040020,
    0x0000000a, 0x00000001, 0x00000007, 0x0004003b, 0x0000000a, 0x0000000b, 0x00000001, 0x00040017, 0x0000000d,
    0x00000006, 0x00000004, 0x00040020, 0x0000000e, 0x00000003, 0x0000000d, 0x0004003b, 0x0000000e, 0x0000000f,
    0x00000003, 0x00040020, 0x00000010, 0x00000001, 0x0000000d, 0x0004003b, 0x00000010, 0x00000011, 0x00000001,
    0x00040015, 0x00000013, 0x00000020, 0x00000000, 0x0004002b, 0x00000013, 0x00000014, 0x00000001, 0x0004001c,
    0x00000015, 0x00000006, 0x00000014, 0x0006001e, 0x00000016, 0x0000000d, 0x00000006, 0x00000015, 0x00000015,
    0x00040020, 0x00000017, 0x00000003, 0x00000016, 0x0004003b, 0x00000017, 0x00000018, 0x00000003, 0x00040015,
    0x00000019, 0x00000020, 0x00000001, 0x0004002b, 0x00000019, 0x0000001a, 0x00000000, 0x0004003b, 0x0000000a,
    0x0000001b, 0x00000001, 0x0004001e, 0x0000001d, 0x00000007, 0x00000019, 0x00040020, 0x0000001e, 0x00000009,
    0x0000001d, 0x0004003b, 0x0000001e, 0x0000001f, 0x00000009, 0x00040020, 0x00000020, 0x00000009, 0x00000007,
    0x0004002b, 0x00000006, 0x00000024, 0x3f800000, 0x0004002b, 0x00000006, 0x00000027, 0x00000000, 0x00050036,
    0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x00000007, 0x0000000c,
    0x0000000b, 0x0003003e, 0x00000009, 0x0000000c, 0x0004003d, 0x0000000d, 0x00000012, 0x00000011, 0x0003003e,
    0x0000000f, 0x00000012, 0x0004003d, 0x00000007, 0x0000001c, 0x0000001b, 0x00050041, 0x00000020, 0x00000021,
    0x0000001f, 0x0000001a, 0x0004003d, 0x00000007, 0x00000022, 0x00000021, 0x00050085, 0x00000007, 0x00000023,
    0x0000001c, 0x00000022, 0x00050050, 0x00000007, 0x00000025, 0x00000024, 0x00000024, 0x00050083, 0x00000007,
    0x00000026, 0x00000023, 0x00000025, 0x00050051, 0x00000006, 0x00000028, 0x00000026, 0x00000000, 0x00050051,
    0x00000006, 0x00000029, 0x00000026, 0x00000001, 0x00070050, 0x0000000d, 0x0000002a, 0x00000028, 0x00000029,
    0x00000027, 0x00000024, 0x00050041, 0x0000000e, 0x0000002b, 0x00000018, 0x0000001a, 0x0003003e, 0x0000002b,
    0x0000002a, 0x000100fd, 0x00010038,
};
static const uint32_t OV_FS[373] = {
    0x07230203, 0x00010600, 0x0008000b, 0x0000003c, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001,
    0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x000b000f, 0x00000004,
    0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000e, 0x0000001b, 0x00000027, 0x0000002a, 0x00000036,
    0x00030010, 0x00000004, 0x00000007, 0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004, 0x6e69616d,
    0x00000000, 0x00030005, 0x00000009, 0x0000006f, 0x00030005, 0x0000000c, 0x00000050, 0x00050006, 0x0000000c,
    0x00000000, 0x6c616373, 0x00000065, 0x00040006, 0x0000000c, 0x00000001, 0x00786574, 0x00030005, 0x0000000e,
    0x00000070, 0x00030005, 0x0000001b, 0x006c6f63, 0x00040005, 0x00000027, 0x616c7461, 0x00000073, 0x00030005,
    0x0000002a, 0x00007675, 0x00040005, 0x00000036, 0x67616d69, 0x00000065, 0x00040047, 0x00000009, 0x0000001e,
    0x00000000, 0x00030047, 0x0000000c, 0x00000002, 0x00050048, 0x0000000c, 0x00000000, 0x00000023, 0x00000000,
    0x00050048, 0x0000000c, 0x00000001, 0x00000023, 0x00000008, 0x00040047, 0x0000001b, 0x0000001e, 0x00000001,
    0x00040047, 0x00000027, 0x00000021, 0x00000000, 0x00040047, 0x00000027, 0x00000022, 0x00000000, 0x00040047,
    0x0000002a, 0x0000001e, 0x00000000, 0x00040047, 0x00000036, 0x00000021, 0x00000001, 0x00040047, 0x00000036,
    0x00000022, 0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006,
    0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007,
    0x0004003b, 0x00000008, 0x00000009, 0x00000003, 0x00040017, 0x0000000a, 0x00000006, 0x00000002, 0x00040015,
    0x0000000b, 0x00000020, 0x00000001, 0x0004001e, 0x0000000c, 0x0000000a, 0x0000000b, 0x00040020, 0x0000000d,
    0x00000009, 0x0000000c, 0x0004003b, 0x0000000d, 0x0000000e, 0x00000009, 0x0004002b, 0x0000000b, 0x0000000f,
    0x00000001, 0x00040020, 0x00000010, 0x00000009, 0x0000000b, 0x0004002b, 0x0000000b, 0x00000013, 0x00000000,
    0x00020014, 0x00000014, 0x00040020, 0x00000016, 0x00000007, 0x00000007, 0x00040020, 0x0000001a, 0x00000001,
    0x00000007, 0x0004003b, 0x0000001a, 0x0000001b, 0x00000001, 0x00040017, 0x0000001c, 0x00000006, 0x00000003,
    0x00040015, 0x0000001f, 0x00000020, 0x00000000, 0x0004002b, 0x0000001f, 0x00000020, 0x00000003, 0x00040020,
    0x00000021, 0x00000001, 0x00000006, 0x00090019, 0x00000024, 0x00000006, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000001, 0x00000000, 0x0003001b, 0x00000025, 0x00000024, 0x00040020, 0x00000026, 0x00000000,
    0x00000025, 0x0004003b, 0x00000026, 0x00000027, 0x00000000, 0x00040020, 0x00000029, 0x00000001, 0x0000000a,
    0x0004003b, 0x00000029, 0x0000002a, 0x00000001, 0x0004002b, 0x0000001f, 0x0000002d, 0x00000000, 0x0004003b,
    0x00000026, 0x00000036, 0x00000000, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0004003b, 0x00000016, 0x00000017, 0x00000007, 0x00050041, 0x00000010, 0x00000011, 0x0000000e,
    0x0000000f, 0x0004003d, 0x0000000b, 0x00000012, 0x00000011, 0x000500aa, 0x00000014, 0x00000015, 0x00000012,
    0x00000013, 0x000300f7, 0x00000019, 0x00000000, 0x000400fa, 0x00000015, 0x00000018, 0x00000034, 0x000200f8,
    0x00000018, 0x0004003d, 0x00000007, 0x0000001d, 0x0000001b, 0x0008004f, 0x0000001c, 0x0000001e, 0x0000001d,
    0x0000001d, 0x00000000, 0x00000001, 0x00000002, 0x00050041, 0x00000021, 0x00000022, 0x0000001b, 0x00000020,
    0x0004003d, 0x00000006, 0x00000023, 0x00000022, 0x0004003d, 0x00000025, 0x00000028, 0x00000027, 0x0004003d,
    0x0000000a, 0x0000002b, 0x0000002a, 0x00050057, 0x00000007, 0x0000002c, 0x00000028, 0x0000002b, 0x00050051,
    0x00000006, 0x0000002e, 0x0000002c, 0x00000000, 0x00050085, 0x00000006, 0x0000002f, 0x00000023, 0x0000002e,
    0x00050051, 0x00000006, 0x00000030, 0x0000001e, 0x00000000, 0x00050051, 0x00000006, 0x00000031, 0x0000001e,
    0x00000001, 0x00050051, 0x00000006, 0x00000032, 0x0000001e, 0x00000002, 0x00070050, 0x00000007, 0x00000033,
    0x00000030, 0x00000031, 0x00000032, 0x0000002f, 0x0003003e, 0x00000017, 0x00000033, 0x000200f9, 0x00000019,
    0x000200f8, 0x00000034, 0x0004003d, 0x00000007, 0x00000035, 0x0000001b, 0x0004003d, 0x00000025, 0x00000037,
    0x00000036, 0x0004003d, 0x0000000a, 0x00000038, 0x0000002a, 0x00050057, 0x00000007, 0x00000039, 0x00000037,
    0x00000038, 0x00050085, 0x00000007, 0x0000003a, 0x00000035, 0x00000039, 0x0003003e, 0x00000017, 0x0000003a,
    0x000200f9, 0x00000019, 0x000200f8, 0x00000019, 0x0004003d, 0x00000007, 0x0000003b, 0x00000017, 0x0003003e,
    0x00000009, 0x0000003b, 0x000100fd, 0x00010038,
};

typedef struct {
    VkImage img;
    VkAlloc a;
    VkImageView view;
    uint32_t w, h, bpp;
    VkImageLayout layout;
} OvGpuTex;

static OvMailbox g_box;
static struct {
    int made, failed;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkDescriptorPool dpool;
    VkDescriptorSet set;
    VkSampler sampler;
    VkShaderModule vs, fs;
    VkPipeline pipe;
    VkFormat pipe_fmt;
    OvGpuTex tex[OV_TEXTURES];
    VkBuf vbuf, ibuf, staging;
    struct { VkImage img; VkImageView view; } target[8];
    int ntargets;
    OvCopy *cur;
    uint64_t checks, drawn, uploads, upload_bytes, allocs;
    uint32_t win_w, win_h;   // atomic: the swapchain's size (target())
} g;

// ---- GfxOverlay

static void ov_show(const OvList *list) { ov_mailbox_put(&g_box, list); }

static int ov_target(uint32_t *w, uint32_t *h) {
    *w = __atomic_load_n(&g.win_w, __ATOMIC_RELAXED), *h = __atomic_load_n(&g.win_h, __ATOMIC_RELAXED);
    return *w && *h;
}

static void ov_stats(OvStats *o) {
    *o = (OvStats){__atomic_load_n(&g.checks, __ATOMIC_RELAXED), g.drawn, g_box.lists, g_box.hides, g.uploads,
                   g.upload_bytes, g.allocs + g_box.allocs};
}

static const GfxOverlay g_overlay = {"vulkan", ov_show, ov_target, ov_stats};
const GfxOverlay *vk_overlay(void) { return &g_overlay; }

// ---- the objects

static VkShaderModule module(const uint32_t *words, size_t bytes) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, bytes, words};
    VkShaderModule m = VK_NULL_HANDLE;
    VK_CHECK(vkCreateShaderModule(g_vk.dev, &ci, NULL, &m));
    return m;
}

// A texture image of w x h pixels (bpp 1: coverage, 4: RGBA) with its view; layout undefined until uploaded.
static void tex_make(OvGpuTex *t, uint32_t w, uint32_t h, uint32_t bpp, const char *what) {
    VkFormat fmt = bpp == 1 ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, fmt, {w, h, 1}, 1, 1,
                            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VK_CHECK(vkCreateImage(g_vk.dev, &ci, NULL, &t->img));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(g_vk.dev, t->img, &r);
    if (!vk_mem_alloc(&r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &t->a, what)) rt_fatal("vk overlay: no memory for %s", what);
    VK_CHECK(vkBindImageMemory(g_vk.dev, t->img, t->a.mem, t->a.off));
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, t->img, VK_IMAGE_VIEW_TYPE_2D, fmt,
                                {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                 VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY},
                                {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VK_CHECK(vkCreateImageView(g_vk.dev, &vi, NULL, &t->view));
    vk_name(VK_OBJECT_TYPE_IMAGE, (uint64_t)t->img, "overlay %s", what);
    t->w = w, t->h = h, t->bpp = bpp, t->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    g.allocs++;
}

static void tex_free(OvGpuTex *t) {
    if (t->view) vkDestroyImageView(g_vk.dev, t->view, NULL);
    if (t->img) vkDestroyImage(g_vk.dev, t->img, NULL), vk_mem_free(&t->a);
    memset(t, 0, sizeof *t);
}

static void bind_textures(void) {
    VkDescriptorImageInfo ii[OV_TEXTURES];
    VkWriteDescriptorSet w[OV_TEXTURES];
    for (int t = 0; t < OV_TEXTURES; t++) {
        ii[t] = (VkDescriptorImageInfo){g.sampler, g.tex[t].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        w[t] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g.set, (uint32_t)t, 0, 1,
                                      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii[t], NULL, NULL};
    }
    vkUpdateDescriptorSets(g_vk.dev, OV_TEXTURES, w, 0, NULL);
}

// The layouts, the sampler, the descriptor set and two 1 x 1 placeholder textures (until the real ones come).
static void make(void) {
    VkDescriptorSetLayoutBinding b[OV_TEXTURES];
    for (uint32_t t = 0; t < OV_TEXTURES; t++)
        b[t] = (VkDescriptorSetLayoutBinding){t, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                              VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, OV_TEXTURES, b};
    VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &dl, NULL, &g.dsl));
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 12};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g.dsl, 1, &pc};
    VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &pl, NULL, &g.layout));
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, OV_TEXTURES};
    VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps};
    VK_CHECK(vkCreateDescriptorPool(g_vk.dev, &dp, NULL, &g.dpool));
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g.dpool, 1, &g.dsl};
    VK_CHECK(vkAllocateDescriptorSets(g_vk.dev, &ai, &g.set));
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR, si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &g.sampler));
    g.vs = module(OV_VS, sizeof OV_VS), g.fs = module(OV_FS, sizeof OV_FS);
    tex_make(&g.tex[OV_TEX_ATLAS], 1, 1, 1, "atlas placeholder");
    tex_make(&g.tex[OV_TEX_IMAGE], 1, 1, 4, "image placeholder");
    bind_textures();
    g.made = 1;
}

static void pipeline(VkFormat fmt) {
    if (g.pipe && g.pipe_fmt == fmt) return;
    if (g.pipe) vkDestroyPipeline(g_vk.dev, g.pipe, NULL);
    VkPipelineShaderStageCreateInfo st[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, g.vs, "main", NULL},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g.fs, "main", NULL}};
    VkVertexInputBindingDescription vb = {0, sizeof(OvVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription va[3] = {{0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
                                               {1, 0, VK_FORMAT_R32G32_SFLOAT, 8},
                                               {2, 0, VK_FORMAT_R8G8B8A8_UNORM, 16}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 1,
                                               &vb, 3, va};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
                                                 VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1,
                                            NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba = {VK_TRUE, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                              VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                              VK_BLEND_OP_ADD, 0xf};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1, cb.pAttachments = &ba;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &fmt};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 2, st, &vi, &ia, NULL,
                                       &vp, &rs, &ms, NULL, &cb, &ds, g.layout};
    VK_CHECK(vkCreateGraphicsPipelines(g_vk.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g.pipe));
    g.pipe_fmt = fmt;
}

// A host-visible buffer of at least n bytes (made again, larger, when too small).
static void host_buf(VkBuf *b, VkDeviceSize n, VkBufferUsageFlags usage, const char *what) {
    if (b->buf && b->size >= n) return;
    if (b->buf) vk_buf_free(b);
    VkDeviceSize size = 64 * 1024;
    while (size < n) size *= 2;
    if (!vk_buf_make(b, size, usage, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, what))
        rt_fatal("vk overlay: no host-visible memory for %s", what);
    g.allocs++;
}

static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, from, to,
                               VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
                               {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 0, NULL, 0, NULL, 1, &b};
    vkCmdPipelineBarrier2(cb, &di);
}

// The texture rows the current copy carries, copied to the GPU; the placeholders replaced by the real sizes.
static void upload(VkCommandBuffer cb) {
    OvCopy *c = g.cur;
    VkDeviceSize need = 0;
    for (int t = 0; t < OV_TEXTURES; t++)
        need += (VkDeviceSize)(c->band_y1[t] - c->band_y0[t]) * c->tex_w[t] * c->tex_bpp[t];
    if (!need) return;
    host_buf(&g.staging, need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, "overlay uploads");
    VkDeviceSize off = 0;
    int rebind = 0;
    for (int t = 0; t < OV_TEXTURES; t++) {
        uint32_t y0 = c->band_y0[t], y1 = c->band_y1[t], w = c->tex_w[t];
        if (y1 <= y0) continue;
        OvGpuTex *x = &g.tex[t];
        if (x->w != w || x->h != c->tex_h[t] || x->bpp != c->tex_bpp[t]) {
            tex_free(x), tex_make(x, w, c->tex_h[t], c->tex_bpp[t], t == OV_TEX_ATLAS ? "glyph atlas" : "image sheet");
            rebind = 1;
        }
        VkDeviceSize n = (VkDeviceSize)(y1 - y0) * w * x->bpp;
        memcpy((uint8_t *)g.staging.a.map + off, c->bands[t], n);
        barrier(cb, x->img, x->layout == VK_IMAGE_LAYOUT_UNDEFINED ? x->layout : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy r = {off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, (int32_t)y0, 0}, {w, y1 - y0, 1}};
        vkCmdCopyBufferToImage(cb, g.staging.buf, x->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        barrier(cb, x->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        x->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        off += n, g.uploads++, g.upload_bytes += n;
        ov_mailbox_uploaded(&g_box, t, c->tex_version[t], c->tex_epoch[t]);
        c->band_y0[t] = c->band_y1[t] = 0;   // uploaded: a re-shown copy does not upload it again
    }
    if (rebind) bind_textures();
}

// The placeholders upload() did not replace or fill: cleared once to nothing so they are defined.
static void placeholders(VkCommandBuffer cb) {
    for (int t = 0; t < OV_TEXTURES; t++) {
        OvGpuTex *x = &g.tex[t];
        if (x->layout != VK_IMAGE_LAYOUT_UNDEFINED) continue;
        barrier(cb, x->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue zero = {{0, 0, 0, 0}};
        VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, x->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
        barrier(cb, x->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        x->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
}

static VkImageView target_view(VkImage img, VkFormat fmt) {
    for (int i = 0; i < g.ntargets; i++)
        if (g.target[i].img == img) return g.target[i].view;
    if (g.ntargets == 8) vk_overlay_forget_targets();
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, fmt,
                                {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                 VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY},
                                {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView v;
    VK_CHECK(vkCreateImageView(g_vk.dev, &vi, NULL, &v));
    g.target[g.ntargets].img = img, g.target[g.ntargets++].view = v;
    return v;
}

void vk_overlay_forget_targets(void) {
    for (int i = 0; i < g.ntargets; i++) vkDestroyImageView(g_vk.dev, g.target[i].view, NULL);
    g.ntargets = 0;
}

void vk_overlay_target_size(uint32_t w, uint32_t h) {
    __atomic_store_n(&g.win_w, w, __ATOMIC_RELAXED), __atomic_store_n(&g.win_h, h, __ATOMIC_RELAXED);
}

int vk_overlay_visible(void) {
    __atomic_add_fetch(&g.checks, 1, __ATOMIC_RELAXED);
    OvCopy *c = ov_mailbox_take(&g_box);
    if (c) g.cur = c;
    return g.cur && !g.cur->hidden && g.cur->list.ncmd && !g.failed;
}

// The list's draws, recorded inside the rendering of the target (w x h pixels).
static void draws(VkCommandBuffer cb, uint32_t w, uint32_t h) {
    const OvList *l = &g.cur->list;
    host_buf(&g.vbuf, (VkDeviceSize)l->nv * sizeof(OvVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, "overlay vertices");
    host_buf(&g.ibuf, (VkDeviceSize)l->ni * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, "overlay indices");
    memcpy(g.vbuf.a.map, l->v, (size_t)l->nv * sizeof(OvVertex));
    memcpy(g.ibuf.a.map, l->idx, (size_t)l->ni * 4);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 1, &g.set, 0, NULL);
    VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cb, 0, 1, &g.vbuf.buf, &zero);
    vkCmdBindIndexBuffer(cb, g.ibuf.buf, 0, VK_INDEX_TYPE_UINT32);
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1};
    vkCmdSetViewport(cb, 0, 1, &vp);
    float sx = (float)w / (float)l->w, sy = (float)h / (float)l->h;
    struct { float scale[2]; int32_t tex; } pc = {{2.0f / (float)l->w, 2.0f / (float)l->h}, -1};
    for (uint32_t i = 0; i < l->ncmd; i++) {
        const OvCmd *c = &l->cmd[i];
        int32_t x0 = (int32_t)((float)c->clip[0] * sx), y0 = (int32_t)((float)c->clip[1] * sy);
        int32_t x1 = (int32_t)((float)c->clip[2] * sx + 0.999f), y1 = (int32_t)((float)c->clip[3] * sy + 0.999f);
        x1 = x1 > (int32_t)w ? (int32_t)w : x1, y1 = y1 > (int32_t)h ? (int32_t)h : y1;
        if (x1 <= x0 || y1 <= y0 || !c->count) continue;
        VkRect2D sc = {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
        vkCmdSetScissor(cb, 0, 1, &sc);
        if (pc.tex != (int32_t)c->tex) {
            pc.tex = (int32_t)c->tex;
            vkCmdPushConstants(cb, g.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        }
        vkCmdDrawIndexed(cb, c->count, 1, c->first, 0, 0);
    }
}

VkImageLayout vk_overlay_record(VkCommandBuffer cb, VkImage img, VkFormat fmt, uint32_t w, uint32_t h,
                                VkImageLayout layout) {
    if (!g.cur || g.cur->hidden || !g.cur->list.ncmd || g.failed) return layout;
    if (!g.made) make();
    pipeline(fmt);
    // The rows first, then the placeholders: upload() frees a placeholder the first atlas or image sheet replaces, so
    // the placeholder must not be in this command buffer yet. Cleared before it (until 2026-12-11), its destruction
    // made the rest of the buffer invalid: 23 validation errors in every boot with the performance monitor on.
    // doc: docs/dev/reference/ui.md#the-vulkan-overlay
    upload(cb);
    placeholders(cb);
    barrier(cb, img, layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = target_view(img, fmt), ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, {w, h}}, 1, 0, 1, &ca, NULL, NULL};
    vkCmdBeginRendering(cb, &ri);
    draws(cb, w, h);
    vkCmdEndRendering(cb);
    g.drawn++;
    return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
}

void vk_overlay_destroy(void) {
    vk_overlay_forget_targets();
    if (!g.made) return;
    for (int t = 0; t < OV_TEXTURES; t++) tex_free(&g.tex[t]);
    if (g.vbuf.buf) vk_buf_free(&g.vbuf);
    if (g.ibuf.buf) vk_buf_free(&g.ibuf);
    if (g.staging.buf) vk_buf_free(&g.staging);
    if (g.pipe) vkDestroyPipeline(g_vk.dev, g.pipe, NULL);
    vkDestroyShaderModule(g_vk.dev, g.vs, NULL), vkDestroyShaderModule(g_vk.dev, g.fs, NULL);
    vkDestroySampler(g_vk.dev, g.sampler, NULL);
    vkDestroyDescriptorPool(g_vk.dev, g.dpool, NULL);
    vkDestroyPipelineLayout(g_vk.dev, g.layout, NULL);
    vkDestroyDescriptorSetLayout(g_vk.dev, g.dsl, NULL);
    memset(&g, 0, sizeof g);
}

void vk_overlay_stats_log(void) {
    OvStats s;
    ov_stats(&s);
    rt_log("vk overlay: %llu present-path checks, %llu pictures drawn over, %llu lists and %llu hides handed over, "
           "%llu texture uploads (%.1f KiB), %llu allocations", (unsigned long long)s.checks,
           (unsigned long long)s.drawn, (unsigned long long)s.lists, (unsigned long long)s.hides,
           (unsigned long long)s.uploads, s.upload_bytes / 1024.0, (unsigned long long)s.allocs);
}
