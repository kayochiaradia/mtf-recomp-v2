// A copy to R11G11B10F on devices without BLIT_DST for that format.
// doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
#include <string.h>

#include "vk_exec.h"

// Embedded GLSL compiled with glslc -O -fshader-stage={vert,frag} (Vulkan SDK 1.4.363).
// #version 450
// void main() {
//     vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
//     gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
// }
static const uint32_t BLIT_VS[] = {
    0x07230203, 0x00010000, 0x000d000b, 0x0000002c, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0007000f, 0x00000000, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000c, 0x0000001d, 0x00040047,
    0x0000000c, 0x0000000b, 0x0000002a, 0x00030047, 0x0000001b, 0x00000002, 0x00050048, 0x0000001b,
    0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000001b, 0x00000001, 0x0000000b, 0x00000001,
    0x00050048, 0x0000001b, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000001b, 0x00000003,
    0x0000000b, 0x00000004, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016,
    0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000002, 0x00040015, 0x0000000a,
    0x00000020, 0x00000001, 0x00040020, 0x0000000b, 0x00000001, 0x0000000a, 0x0004003b, 0x0000000b,
    0x0000000c, 0x00000001, 0x0004002b, 0x0000000a, 0x0000000e, 0x00000001, 0x0004002b, 0x0000000a,
    0x00000010, 0x00000002, 0x00040017, 0x00000017, 0x00000006, 0x00000004, 0x00040015, 0x00000018,
    0x00000020, 0x00000000, 0x0004002b, 0x00000018, 0x00000019, 0x00000001, 0x0004001c, 0x0000001a,
    0x00000006, 0x00000019, 0x0006001e, 0x0000001b, 0x00000017, 0x00000006, 0x0000001a, 0x0000001a,
    0x00040020, 0x0000001c, 0x00000003, 0x0000001b, 0x0004003b, 0x0000001c, 0x0000001d, 0x00000003,
    0x0004002b, 0x0000000a, 0x0000001e, 0x00000000, 0x0004002b, 0x00000006, 0x00000020, 0x40000000,
    0x0004002b, 0x00000006, 0x00000022, 0x3f800000, 0x0004002b, 0x00000006, 0x00000025, 0x00000000,
    0x00040020, 0x00000029, 0x00000003, 0x00000017, 0x0005002c, 0x00000007, 0x0000002b, 0x00000022,
    0x00000022, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x0004003d, 0x0000000a, 0x0000000d, 0x0000000c, 0x000500c4, 0x0000000a, 0x0000000f, 0x0000000d,
    0x0000000e, 0x000500c7, 0x0000000a, 0x00000011, 0x0000000f, 0x00000010, 0x0004006f, 0x00000006,
    0x00000012, 0x00000011, 0x000500c7, 0x0000000a, 0x00000014, 0x0000000d, 0x00000010, 0x0004006f,
    0x00000006, 0x00000015, 0x00000014, 0x00050050, 0x00000007, 0x00000016, 0x00000012, 0x00000015,
    0x0005008e, 0x00000007, 0x00000021, 0x00000016, 0x00000020, 0x00050083, 0x00000007, 0x00000024,
    0x00000021, 0x0000002b, 0x00050051, 0x00000006, 0x00000026, 0x00000024, 0x00000000, 0x00050051,
    0x00000006, 0x00000027, 0x00000024, 0x00000001, 0x00070050, 0x00000017, 0x00000028, 0x00000026,
    0x00000027, 0x00000025, 0x00000022, 0x00050041, 0x00000029, 0x0000002a, 0x0000001d, 0x0000001e,
    0x0003003e, 0x0000002a, 0x00000028, 0x000100fd, 0x00010038,
};
// #version 450
// layout(set = 0, binding = 0) uniform sampler2D source;
// layout(push_constant) uniform Rectangles { vec4 src; vec4 dst; } rect;
// layout(location = 0) out vec4 colour;
// void main() {
//     vec2 at = (gl_FragCoord.xy - rect.dst.xy) / rect.dst.zw;
//     vec2 texel = rect.src.xy + at * rect.src.zw;
//     colour = textureLod(source, texel / vec2(textureSize(source, 0)), 0.0);
// }
static const uint32_t BLIT_FS[] = {
    0x07230203, 0x00010000, 0x000d000b, 0x00000038, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x00000032, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x00000000, 0x00000001, 0x0007000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000c,
    0x00000029, 0x00030010, 0x00000004, 0x00000007, 0x00040047, 0x0000000c, 0x0000000b, 0x0000000f,
    0x00030047, 0x0000000f, 0x00000002, 0x00050048, 0x0000000f, 0x00000000, 0x00000023, 0x00000000,
    0x00050048, 0x0000000f, 0x00000001, 0x00000023, 0x00000010, 0x00040047, 0x00000029, 0x0000001e,
    0x00000000, 0x00040047, 0x0000002d, 0x00000021, 0x00000000, 0x00040047, 0x0000002d, 0x00000022,
    0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006,
    0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000002, 0x00040017, 0x0000000a, 0x00000006,
    0x00000004, 0x00040020, 0x0000000b, 0x00000001, 0x0000000a, 0x0004003b, 0x0000000b, 0x0000000c,
    0x00000001, 0x0004001e, 0x0000000f, 0x0000000a, 0x0000000a, 0x00040020, 0x00000010, 0x00000009,
    0x0000000f, 0x0004003b, 0x00000010, 0x00000011, 0x00000009, 0x00040015, 0x00000012, 0x00000020,
    0x00000001, 0x0004002b, 0x00000012, 0x00000013, 0x00000001, 0x00040020, 0x00000014, 0x00000009,
    0x0000000a, 0x0004002b, 0x00000012, 0x0000001e, 0x00000000, 0x00040020, 0x00000028, 0x00000003,
    0x0000000a, 0x0004003b, 0x00000028, 0x00000029, 0x00000003, 0x00090019, 0x0000002a, 0x00000006,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x0003001b, 0x0000002b,
    0x0000002a, 0x00040020, 0x0000002c, 0x00000000, 0x0000002b, 0x0004003b, 0x0000002c, 0x0000002d,
    0x00000000, 0x00040017, 0x00000032, 0x00000012, 0x00000002, 0x0004002b, 0x00000006, 0x00000036,
    0x00000000, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x0004003d, 0x0000000a, 0x0000000d, 0x0000000c, 0x0007004f, 0x00000007, 0x0000000e, 0x0000000d,
    0x0000000d, 0x00000000, 0x00000001, 0x00050041, 0x00000014, 0x00000015, 0x00000011, 0x00000013,
    0x0004003d, 0x0000000a, 0x00000016, 0x00000015, 0x0007004f, 0x00000007, 0x00000017, 0x00000016,
    0x00000016, 0x00000000, 0x00000001, 0x00050083, 0x00000007, 0x00000018, 0x0000000e, 0x00000017,
    0x0007004f, 0x00000007, 0x0000001b, 0x00000016, 0x00000016, 0x00000002, 0x00000003, 0x00050088,
    0x00000007, 0x0000001c, 0x00000018, 0x0000001b, 0x00050041, 0x00000014, 0x0000001f, 0x00000011,
    0x0000001e, 0x0004003d, 0x0000000a, 0x00000020, 0x0000001f, 0x0007004f, 0x00000007, 0x00000021,
    0x00000020, 0x00000020, 0x00000000, 0x00000001, 0x0007004f, 0x00000007, 0x00000025, 0x00000020,
    0x00000020, 0x00000002, 0x00000003, 0x00050085, 0x00000007, 0x00000026, 0x0000001c, 0x00000025,
    0x00050081, 0x00000007, 0x00000027, 0x00000021, 0x00000026, 0x0004003d, 0x0000002b, 0x0000002e,
    0x0000002d, 0x0004003d, 0x0000002b, 0x00000030, 0x0000002d, 0x00040064, 0x0000002a, 0x00000031,
    0x00000030, 0x00050067, 0x00000032, 0x00000033, 0x00000031, 0x0000001e, 0x0004006f, 0x00000007,
    0x00000034, 0x00000033, 0x00050088, 0x00000007, 0x00000035, 0x00000027, 0x00000034, 0x00070058,
    0x0000000a, 0x00000037, 0x0000002e, 0x00000035, 0x00000002, 0x00000036, 0x0003003e, 0x00000029,
    0x00000037, 0x000100fd, 0x00010038,
};

// The triangle that covers the viewport, for another pass of this back end (vk_stencil_clear.c). The caller destroys it.
VkShaderModule vk_blit_triangle(void) { return vk_screen_shader(BLIT_VS, sizeof BLIT_VS); }

// Only the replay thread records copies. Each submission owns its descriptor sets until its fence completes.
static struct {
    VkDescriptorSetLayout bindings;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkSampler sampler[2];
} blit;

typedef struct { float src[4], dst[4]; } Rectangles;

// doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
static void make_blit(void) {
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b};
    VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &dl, NULL, &blit.bindings));
    VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Rectangles)};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &blit.bindings, 1, &pc};
    VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &pl, NULL, &blit.layout));
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    for (int i = 0; i < 2; i++) {
        si.magFilter = si.minFilter = i ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &blit.sampler[i]));
    }
    VkShaderModule vs = vk_screen_shader(BLIT_VS, sizeof BLIT_VS);
    VkShaderModule fs = vk_screen_shader(BLIT_FS, sizeof BLIT_FS);
    VkPipelineVertexInputStateCreateInfo input = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    blit.pipeline = vk_screen_pipeline(VK_FORMAT_B10G11R11_UFLOAT_PACK32, blit.layout, vs, fs, &input, VK_FALSE);
    vkDestroyShaderModule(g_vk.dev, fs, NULL);
    vkDestroyShaderModule(g_vk.dev, vs, NULL);
}

// doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
void vk_blit_destroy(void) {
    if (!blit.pipeline) return;
    vkDestroyPipeline(g_vk.dev, blit.pipeline, NULL);
    vkDestroyPipelineLayout(g_vk.dev, blit.layout, NULL);
    vkDestroyDescriptorSetLayout(g_vk.dev, blit.bindings, NULL);
    for (int i = 0; i < 2; i++) vkDestroySampler(g_vk.dev, blit.sampler[i], NULL);
    memset(&blit, 0, sizeof blit);
}

// Use the actual views, so sampling decodes sRGB and the colour attachment packs R11G11B10 even when
// its backing image was first created as RGBA8. Signed spans keep the source and destination flips.
// doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
int vk_blit_r11(VkRec *r, const VkTexView *src, const VkTexView *dst, const VkImageBlit *b, VkFilter filter) {
    if (!(src->copy_2d & VK_IMAGE_USAGE_SAMPLED_BIT) || src->integer || src->aspect != VK_IMAGE_ASPECT_COLOR_BIT ||
        !(dst->copy_2d & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || b->srcSubresource.layerCount != 1 ||
        b->dstSubresource.layerCount != 1 || b->srcSubresource.baseArrayLayer != src->base_layer ||
        b->dstSubresource.baseArrayLayer != dst->base_layer ||
        (src->image == dst->image && src->base_level == dst->base_level && src->base_layer == dst->base_layer)) {
        vk_exec_once("r11 blit", "vk exec: R11G11B10F copy needs distinct single-sample 2D colour views on this GPU "
                     "(formats %d to %d, layers %u): skipped", src->format, dst->format, b->dstSubresource.layerCount);
        return 0;
    }
    const VkOffset3D *s = b->srcOffsets, *d = b->dstOffsets;
    for (int i = 0; i < 2; i++) {
        if ((uint32_t)s[i].x > src->width || (uint32_t)s[i].y > src->height ||
            (uint32_t)d[i].x > dst->width || (uint32_t)d[i].y > dst->height) {
            vk_exec_once("r11 bounds", "vk exec: R11G11B10F copy rectangle exceeds its view: skipped");
            return 0;
        }
    }
    int x = d[0].x < d[1].x ? d[0].x : d[1].x, y = d[0].y < d[1].y ? d[0].y : d[1].y;
    uint32_t w = (uint32_t)((d[0].x > d[1].x ? d[0].x : d[1].x) - x);
    uint32_t h = (uint32_t)((d[0].y > d[1].y ? d[0].y : d[1].y) - y);
    if (!w || !h) return 0;
    if (!blit.pipeline) make_blit();
    VkDescriptorSet set = vk_job_descriptor_set(r->job, blit.bindings);
    VkDescriptorImageInfo ii = {blit.sampler[filter == VK_FILTER_LINEAR], src->view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1,
                                  VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(g_vk.dev, 1, &write, 0, NULL);
    VkRenderingAttachmentInfo att = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = dst->view, att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo pass = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    pass.renderArea = (VkRect2D){{x, y}, {w, h}};
    pass.layerCount = 1, pass.colorAttachmentCount = 1, pass.pColorAttachments = &att;
    VkViewport vp = {(float)x, (float)y, (float)w, (float)h, 0.0f, 1.0f};
    Rectangles push = {{s[0].x, s[0].y, s[1].x - s[0].x, s[1].y - s[0].y},
                       {d[0].x, d[0].y, d[1].x - d[0].x, d[1].y - d[0].y}};
    vkCmdBeginRendering(r->cb, &pass);
    vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, blit.pipeline);
    vkCmdBindDescriptorSets(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, blit.layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(r->cb, blit.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
    vkCmdSetViewport(r->cb, 0, 1, &vp);
    vkCmdSetScissor(r->cb, 0, 1, &pass.renderArea);
    vkCmdDraw(r->cb, 3, 1, 0, 0);
    vkCmdEndRendering(r->cb);
    vk_exec_invalidate_graphics(r);
    return 1;
}

void vk_exec_invalidate_graphics(VkRec *r) {
    // Static pipeline state invalidates the corresponding dynamic commands, including vertex strides.
    r->bound_graphics = VK_NULL_HANDLE;
    r->descriptor_layout = VK_NULL_HANDLE;
    r->have_depth_state = r->have_raster_state = 0;
    r->viewport_count = r->scissor_count = 0;
    memset(r->vertices.buffer, 0, sizeof r->vertices.buffer);
}
