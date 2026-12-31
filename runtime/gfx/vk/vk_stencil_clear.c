// A stencil clear that keeps some bits. vkCmdClearAttachments writes all eight whatever the write mask is, so the
// rectangle is drawn, with the stencil replaced under the mask. Replay thread only.
// doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
#include <string.h>

#include "vk_exec.h"
#include "vk_scale.h"

static struct {
    VkPipelineLayout layout;
    struct { VkFormat format; VkSampleCountFlagBits samples; VkPipeline pipeline; } made[4];
    unsigned count;
} clear;

static VkPipeline pipeline_for(const VkTexView *depth) {
    VkSampleCountFlagBits samples = (VkSampleCountFlagBits)(depth->samples ? depth->samples : 1);
    for (unsigned i = 0; i < clear.count; i++)
        if (clear.made[i].format == depth->format && clear.made[i].samples == samples) return clear.made[i].pipeline;
    if (clear.count == sizeof clear.made / sizeof clear.made[0]) return VK_NULL_HANDLE;
    if (!clear.layout) {
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &pl, NULL, &clear.layout));
    }
    VkShaderModule vs = vk_blit_triangle();
    VkPipelineShaderStageCreateInfo stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
                                             VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL};
    VkPipelineVertexInputStateCreateInfo input = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
                                                 VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1,
                                            NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = samples;
    VkStencilOpState op = {VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS, 0xff};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.stencilTestEnable = VK_TRUE, ds.front = ds.back = op;
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
                            VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 4, dyn};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.depthAttachmentFormat = depth->depth ? depth->format : VK_FORMAT_UNDEFINED;
    ri.stencilAttachmentFormat = depth->format;
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 1, &stage, &input, &ia,
                                       NULL, &vp, &rs, &ms, &ds, NULL, &dy, clear.layout};
    VkPipeline p = VK_NULL_HANDLE;
    VK_CHECK(vkCreateGraphicsPipelines(g_vk.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p));
    vkDestroyShaderModule(g_vk.dev, vs, NULL);
    clear.made[clear.count].format = depth->format, clear.made[clear.count].samples = samples;
    clear.made[clear.count++].pipeline = p;
    return p;
}

int vk_stencil_clear(VkRec *r, VkRect2D rect, uint32_t value, uint32_t mask) {
    const VkTexView *d = r->depth;
    if (!d || !d->stencil || r->layers != 1) return 0;   // a layered target would need a draw per layer
    VkPipeline p = pipeline_for(d);
    if (!p) return 0;
    uint32_t w = r->width, h = r->height;
    vk_exec_end_pass(r);
    VkRenderingAttachmentInfo za = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, d->view, VK_IMAGE_LAYOUT_GENERAL};
    za.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, za.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingAttachmentInfo sa = za;
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, {w, h}}, 1, 0, 0, NULL,
                          d->depth ? &za : NULL, &sa};
    if (vk_scene_on) vk_scale_rendering(r, &ri, NULL, &za, &sa);   // `rect` is in the reduced scene's pixels already
    VkViewport vp = {0, 0, (float)ri.renderArea.extent.width, (float)ri.renderArea.extent.height, 0, 1};
    vkCmdBeginRendering(r->cb, &ri);
    vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdSetViewport(r->cb, 0, 1, &vp);
    vkCmdSetScissor(r->cb, 0, 1, &rect);
    vkCmdSetStencilWriteMask(r->cb, VK_STENCIL_FACE_FRONT_AND_BACK, mask);
    vkCmdSetStencilReference(r->cb, VK_STENCIL_FACE_FRONT_AND_BACK, value);
    vkCmdDraw(r->cb, 3, 1, 0, 0);
    vkCmdEndRendering(r->cb);
    vk_exec_barrier(r->cb);
    vk_exec_invalidate_graphics(r);
    return 1;
}

void vk_stencil_clear_destroy(void) {
    for (unsigned i = 0; i < clear.count; i++) vkDestroyPipeline(g_vk.dev, clear.made[i].pipeline, NULL);
    if (clear.layout) vkDestroyPipelineLayout(g_vk.dev, clear.layout, NULL);
    memset(&clear, 0, sizeof clear);
}
