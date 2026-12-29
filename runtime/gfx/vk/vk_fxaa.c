// The game's scene composite doubles as its FXAA pass. Keep the composite and the following HUD when FXAA is off.
// doc: docs/dev/reference/vk-pipelines.md#game-anti-aliasing
#include <string.h>

#include "base/log.h"
#include "vk_scene.h"

static int g_enabled = 1;

void vk_fxaa_set(int on) { __atomic_store_n(&g_enabled, on, __ATOMIC_RELAXED); }

int vk_fxaa_enabled(void) { return !vk_aa_disabled() && __atomic_load_n(&g_enabled, __ATOMIC_RELAXED); }

static int g_noted, g_drawn;

void vk_fxaa_note(void) { g_noted = 1; }

void vk_fxaa_present(void) {
    __atomic_store_n(&g_drawn, g_noted, __ATOMIC_RELAXED);
    g_noted = 0;
}

int vk_fxaa_drawn(void) { return __atomic_load_n(&g_drawn, __ATOMIC_RELAXED); }

static int composite_target(const VkGfxKey *k) {
    return !k->depth_fmt && !k->stencil_fmt && k->color_fmt[0] &&
           k->topology_class == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && !k->shader[2] && !k->shader[3] && !k->shader[4];
}

// Translation objects are available during prewarm before any game program is bound.
int vk_fxaa_candidate(const VkGfxKey *k, const VkShader *vs, const VkShader *fs) {
    // The replacement reads UV at location zero. A composite tag alone cannot provide that vertex output.
    return fs && fs->game_composite && vs && (vs->outputs_generic & 1u) && composite_target(k);
}

int vk_fxaa_bypass(const VkGfxKey *k) {
    if ((vk_fxaa_enabled() && !vk_scene_resolved()) || !composite_target(k) || !k->shader[1] || !k->shader[0]) return 0;
    const VkShader *fs = vk_shader_get(k->shader[1]);
    return fs && fs->game_composite && vk_fxaa_candidate(k, vk_shader_get(k->shader[0]), fs);
}

int vk_fxaa_interface(const VkShader *fs) {
    return fs->stage == 1 && fs->nbind == 2 && fs->bind[1].kind == VKB_TEXTURE && fs->bind[1].binding == VK_STAGE_BINDINGS + 1 &&
           fs->inputs_mask == 1 && fs->outputs_mask == 15 &&
           !strcmp(fs->key, "37a563c6c766079c96a4772fea01094ce2d82c076ba7bb62dcb5ed508228829d");
}

// The replay thread sees the actual sampled view and render target. Report only changes in their sizes.
void vk_fxaa_sizes(uint32_t width, uint32_t height, uint32_t out_w, uint32_t out_h) {
    static uint32_t last[4];
    const uint32_t sizes[4] = {width, height, out_w, out_h};
    if (memcmp(last, sizes, sizeof last)) {
        memcpy(last, sizes, sizeof last);
        rt_log("vk: scene composite samples %ux%u into %ux%u", width, height, out_w, out_h);
    }
}

// Host fragment compiled with sm86.spirv.shaderc.Shaderc for Vulkan 1.3. The fragment bindings start at 64.
// #version 450
// layout(location=0) noperspective in vec4 uv;
// layout(location=0) out vec4 pixel;
// layout(binding=65) uniform sampler2D scene;
// void main() { pixel = textureLod(scene, uv.xy, 0.0); }
_Static_assert(VK_STAGE_BINDINGS == 64, "recompile the scene sampler for the new fragment binding");
static const uint32_t SCENE_SAMPLE[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x00000016, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001,
    0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0008000f, 0x00000004,
    0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000d, 0x00000010, 0x00030010, 0x00000004, 0x00000007,
    0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00040047, 0x0000000d, 0x00000021, 0x00000041, 0x00040047,
    0x0000000d, 0x00000022, 0x00000000, 0x00030047, 0x00000010, 0x0000000d, 0x00040047, 0x00000010, 0x0000001e,
    0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020,
    0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b,
    0x00000008, 0x00000009, 0x00000003, 0x00090019, 0x0000000a, 0x00000006, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000001, 0x00000000, 0x0003001b, 0x0000000b, 0x0000000a, 0x00040020, 0x0000000c, 0x00000000,
    0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000000, 0x00040020, 0x0000000f, 0x00000001, 0x00000007,
    0x0004003b, 0x0000000f, 0x00000010, 0x00000001, 0x00040017, 0x00000011, 0x00000006, 0x00000002, 0x0004002b,
    0x00000006, 0x00000014, 0x00000000, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0004003d, 0x0000000b, 0x0000000e, 0x0000000d, 0x0004003d, 0x00000007, 0x00000012, 0x00000010,
    0x0007004f, 0x00000011, 0x00000013, 0x00000012, 0x00000012, 0x00000000, 0x00000001, 0x00070058, 0x00000007,
    0x00000015, 0x0000000e, 0x00000013, 0x00000002, 0x00000014, 0x0003003e, 0x00000009, 0x00000015, 0x000100fd,
    0x00010038,
};

VkShaderModule vk_fxaa_scene_module(void) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof SCENE_SAMPLE, SCENE_SAMPLE};
    VkShaderModule module = VK_NULL_HANDLE;
    return vkCreateShaderModule(g_vk.dev, &ci, NULL, &module) == VK_SUCCESS ? module : VK_NULL_HANDLE;
}
