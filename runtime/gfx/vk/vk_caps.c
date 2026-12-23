// The capability table: everything the Vulkan back end relies on, read once from the chosen physical device, each row
// either required (missing: the back end refuses the device, naming what it lacks) or optional with the fallback the
// back end then takes. Vendor SDK eligibility belongs here alongside features, extensions and limits.
// doc: docs/dev/reference/vk-caps.md
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "vk_int.h"

// What the device offers, read once.
typedef struct {
    VkPhysicalDeviceProperties2 p;
    VkPhysicalDeviceVulkan11Properties p11;
    VkPhysicalDeviceVulkan13Properties p13;
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT host;
    VkPhysicalDevicePresentIdFeaturesKHR ids;
    VkPhysicalDeviceAntiLagFeaturesAMD anti;
    VkPhysicalDeviceFeatures2 f;
    VkPhysicalDeviceVulkan11Features f11;
    VkPhysicalDeviceVulkan12Features f12;
    VkPhysicalDeviceVulkan13Features f13;
    VkPhysicalDeviceDepthClipControlFeaturesEXT clip;
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT libraries;
    VkPhysicalDeviceCustomBorderColorFeaturesEXT border;
    VkPhysicalDeviceRobustness2FeaturesEXT robust2;
    VkPhysicalDeviceIndexTypeUint8FeaturesEXT u8;
    VkPhysicalDeviceFaultFeaturesEXT fault;
    VkPhysicalDeviceMemoryPriorityFeaturesEXT priority;
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable;
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR matrix;
    VkPhysicalDeviceShaderFloat8FeaturesEXT fp8;
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR derivatives;
    VkPhysicalDeviceDiagnosticsConfigFeaturesNV nvdiag;
    VkExtensionProperties *ext;
    uint32_t next;
} Probe;

static uint32_t ext_version(const Probe *p, const char *name) {
    for (uint32_t i = 0; i < p->next; i++)
        if (!strcmp(p->ext[i].extensionName, name)) return p->ext[i].specVersion;
    return 0;
}

static int has_ext(const Probe *p, const char *name) { return ext_version(p, name) != 0; }

static void probe_read(VkPhysicalDevice pd, Probe *p) {
    memset(p, 0, sizeof *p);
    vkEnumerateDeviceExtensionProperties(pd, NULL, &p->next, NULL);
    p->ext = calloc(p->next ? p->next : 1, sizeof *p->ext);
    vkEnumerateDeviceExtensionProperties(pd, NULL, &p->next, p->ext);
    p->host.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
    p->p13 = (VkPhysicalDeviceVulkan13Properties){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES,
                                                  has_ext(p, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) ? &p->host : NULL};
    p->p11 = (VkPhysicalDeviceVulkan11Properties){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, &p->p13};
    p->p = (VkPhysicalDeviceProperties2){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p->p11};
    vkGetPhysicalDeviceProperties(pd, &p->p.properties);
    if (p->p.properties.apiVersion >= VK_API_VERSION_1_3) vkGetPhysicalDeviceProperties2(pd, &p->p);
    void *chain = NULL;
#define LINK(s, type, ext_name)                                                                                        \
    if (!(ext_name) || has_ext(p, (ext_name))) {                                                                       \
        p->s.sType = type;                                                                                             \
        p->s.pNext = chain;                                                                                            \
        chain = &p->s;                                                                                                 \
    }
    LINK(ids, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR, VK_KHR_PRESENT_ID_EXTENSION_NAME)
    LINK(anti, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ANTI_LAG_FEATURES_AMD, VK_AMD_ANTI_LAG_EXTENSION_NAME)
    LINK(matrix, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME)
    LINK(fp8, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT, VK_EXT_SHADER_FLOAT8_EXTENSION_NAME)
    LINK(derivatives, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR,
         VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME)
    LINK(clip, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT, VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME)
    LINK(libraries, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT,
         VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME)
    LINK(border, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT,
         VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME)
    LINK(robust2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME)
    LINK(u8, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT, VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME)
    LINK(fault, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT, VK_EXT_DEVICE_FAULT_EXTENSION_NAME)
    LINK(priority, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME)
    LINK(pageable, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT,
         VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME)
    LINK(nvdiag, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DIAGNOSTICS_CONFIG_FEATURES_NV,
         VK_NV_DEVICE_DIAGNOSTICS_CONFIG_EXTENSION_NAME)
    LINK(f13, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, NULL)
    LINK(f12, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, NULL)
    LINK(f11, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, NULL)
#undef LINK
    p->f = (VkPhysicalDeviceFeatures2){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, chain};
    if (p->p.properties.apiVersion >= VK_API_VERSION_1_3) vkGetPhysicalDeviceFeatures2(pd, &p->f);
}

static int fmt_ok(VkPhysicalDevice pd, VkFormat f, VkFormatFeatureFlags need) {
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(pd, f, &fp);
    return (fp.optimalTilingFeatures & need) == need;
}

// ---- the table. kind R: required; O: optional, `fallback` says what the back end does without it.
typedef struct {
    const char *name, *what, *fallback;
    char kind;
    int (*test)(VkPhysicalDevice pd, const Probe *p, VkCaps *c);   // 1 present (and fills caps)
} Row;

#define T(fn) static int fn(VkPhysicalDevice pd, const Probe *p, VkCaps *c)
// doc: docs/dev/reference/vk-caps.md#fidelityfx-upscaling
T(t_fsr_matrix) { return c->fsr_matrix = p->matrix.cooperativeMatrix; }
T(t_fsr_fp8) {
    return c->fsr_matrix_fp8 = p->matrix.cooperativeMatrix && p->fp8.shaderFloat8 && p->fp8.shaderFloat8CooperativeMatrix;
}
T(t_fsr_derivatives) {
    return c->fsr_derivatives = p->derivatives.computeDerivativeGroupLinear || p->derivatives.computeDerivativeGroupQuads;
}
T(t_fsr_storage) {
    return c->fsr_storage = fmt_ok(pd, VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
}
// doc: docs/dev/reference/vk-caps.md#ngx-super-sampling
T(t_ngx) { (void)pd; return c->ngx_candidate = p->p.properties.vendorID == 0x10de; }
// doc: docs/dev/reference/latency.md#device-selection
int vk_latency_pick(uint32_t vendor, uint32_t nv_revision, int ids, int amd_feature) {
    if (vendor == 0x10de && nv_revision >= 3 && ids) return VK_LAT_REFLEX;
    if (vendor == 0x1002 && amd_feature) return VK_LAT_ANTI;
    return VK_LAT_OWN;
}
T(t_latency) {
    (void)pd;
    c->latency = vk_latency_pick(p->p.properties.vendorID, ext_version(p, VK_NV_LOW_LATENCY_2_EXTENSION_NAME),
                                 p->ids.presentId && g_vk.surface_caps2, p->anti.antiLag);
    return c->latency != VK_LAT_OWN;
}
T(t_api) { (void)pd, (void)c; return p->p.properties.apiVersion >= VK_API_VERSION_1_3; }
T(t_dynrender) { (void)pd, (void)c; return p->f13.dynamicRendering && p->f13.synchronization2; }
T(t_timeline) { (void)pd, (void)c; return p->f12.timelineSemaphore; }
T(t_queue) {
    (void)p, (void)c;
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, NULL);
    VkQueueFamilyProperties q[32];
    if (n > 32) n = 32;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, q);
    for (uint32_t i = 0; i < n; i++)
        if ((q[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
            return 1;
    return 0;
}
T(t_core_features) {
    (void)pd, (void)c;
    const VkPhysicalDeviceFeatures *f = &p->f.features;
    return f->independentBlend && f->fragmentStoresAndAtomics && f->vertexPipelineStoresAndAtomics && f->imageCubeArray &&
           f->shaderClipDistance && f->fullDrawIndexUint32;
}
T(t_storage_read_fmt) { (void)pd; return c->storage_read_wo_format = p->f.features.shaderStorageImageReadWithoutFormat; }
T(t_storage_write_fmt) { (void)pd; return c->storage_write_wo_format = p->f.features.shaderStorageImageWriteWithoutFormat; }
T(t_demote) { (void)pd; return c->demote = p->f13.shaderDemoteToHelperInvocation; }
T(t_bc) { (void)pd; return c->bc = p->f.features.textureCompressionBC; }
T(t_push_descriptors) {
    if (!has_ext(p, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) return 0;
    VkPhysicalDevicePushDescriptorPropertiesKHR push = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &push};
    vkGetPhysicalDeviceProperties2(pd, &props);
    c->max_push_descriptors = push.maxPushDescriptors;
    return c->max_push_descriptors != 0;
}
// doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
T(t_cache_control) { (void)pd; return c->cache_control = p->f13.pipelineCreationCacheControl; }
T(t_fast_link) {
    if (!p->libraries.graphicsPipelineLibrary || !has_ext(p, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)) return 0;
    VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT lib = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &lib};
    vkGetPhysicalDeviceProperties2(pd, &props);
    return c->fast_link = !!lib.graphicsPipelineLibraryFastLinking;
}
T(t_host_import) {
    (void)pd;
    if (!has_ext(p, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) || !p->host.minImportedHostPointerAlignment) return 0;
    c->import_align = p->host.minImportedHostPointerAlignment;
    return c->host_import = c->import_align <= 65536;
}
T(t_clip) { (void)pd; return c->depth_clip_control = p->clip.depthClipControl; }
T(t_border) { (void)pd; return c->custom_border = p->border.customBorderColors && p->border.customBorderColorWithoutFormat; }
T(t_robust2) {
    (void)pd;
    c->null_descriptor = p->robust2.nullDescriptor;
    return c->robust2 = p->robust2.robustBufferAccess2;
}
T(t_u8) { (void)pd; return c->index_u8 = p->u8.indexTypeUint8; }
T(t_multi_draw) { (void)pd; return c->multi_draw_indirect = p->f.features.multiDrawIndirect; }
T(t_ind_first) { (void)pd; return c->indirect_first_instance = p->f.features.drawIndirectFirstInstance; }
T(t_ind_count) { (void)pd; return c->draw_indirect_count = p->f12.drawIndirectCount; }
T(t_fault) {
    (void)pd;
    c->fault_binary = p->fault.deviceFaultVendorBinary;
    return c->device_fault = p->fault.deviceFault;
}
T(t_nvdiag) { (void)pd; return c->nv_diag = p->nvdiag.diagnosticsConfig; }
T(t_budget) { (void)pd; return c->memory_budget = has_ext(p, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME); }
// doc: docs/dev/reference/vk-memory.md#priorities
T(t_priority) {
    (void)pd;
    c->memory_pageable = p->priority.memoryPriority && p->pageable.pageableDeviceLocalMemory;
    return c->memory_priority = p->priority.memoryPriority;
}
T(t_swapchain) { (void)pd; return c->swapchain = has_ext(p, VK_KHR_SWAPCHAIN_EXTENSION_NAME); }
T(t_r11_blit) {
    (void)p;
    return c->r11_blit_dst = fmt_ok(pd, VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_FEATURE_BLIT_DST_BIT);
}
T(t_d24s8) {
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    (void)p;
    c->x8d24 = fmt_ok(pd, VK_FORMAT_X8_D24_UNORM_PACK32, need);
    return c->d24s8 = fmt_ok(pd, VK_FORMAT_D24_UNORM_S8_UINT, need);
}
// The game's scene depth (D24S8, or the D32F_S8 the d24s8 row falls back to) restored from a reduced view by a blit.
T(t_depth_blit) {
    (void)p;
    VkFormat depth = c->d24s8 ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
    return c->depth_blit = fmt_ok(pd, depth, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT);
}
T(t_geometry) { (void)pd; return c->geometry = p->f.features.geometryShader; }
T(t_tess) { (void)pd; return c->tess = p->f.features.tessellationShader; }
T(t_float64) { (void)pd; return c->float64 = p->f.features.shaderFloat64; }
T(t_int64) { (void)pd; return c->int64 = p->f.features.shaderInt64; }
T(t_int16) { (void)pd; return c->int16 = p->f.features.shaderInt16; }
T(t_aniso) { (void)pd; return c->aniso = p->f.features.samplerAnisotropy; }
T(t_depth_bounds) { (void)pd; return c->depth_bounds = p->f.features.depthBounds; }
T(t_logic_op) { (void)pd; return c->logic_op = p->f.features.logicOp; }
T(t_dual_src) { (void)pd; return c->dual_src = p->f.features.dualSrcBlend; }
T(t_wide_lines) { (void)pd; return c->wide_lines = p->f.features.wideLines; }
T(t_subgroup) {
    (void)pd;
    c->subgroup_size = p->p11.subgroupSize;
    c->subgroup_ops = p->p11.subgroupSupportedOperations;
    c->subgroup_stages = p->p11.subgroupSupportedStages;
    c->subgroup_min = p->p13.minSubgroupSize, c->subgroup_max = p->p13.maxSubgroupSize;
    c->subgroup_req_stages = p->p13.requiredSubgroupSizeStages;
    c->quad_all_stages = p->p11.subgroupQuadOperationsInAllStages;
    c->max_compute_subgroups = p->p13.maxComputeWorkgroupSubgroups;
    c->full_subgroups = p->f13.computeFullSubgroups;
    return c->subgroup_ctl = p->f13.subgroupSizeControl;
}
#undef T

static const Row ROWS[] = {
    {"vulkan-1.3", "Vulkan 1.3 (the driver's API version)", NULL, 'R', t_api},
    {"dynamic-rendering", "dynamicRendering and synchronization2 (Vulkan 1.3 core)", NULL, 'R', t_dynrender},
    {"timeline-semaphore", "timelineSemaphore (fences of the GPU's progress)", NULL, 'R', t_timeline},
    {"graphics-queue", "a queue family with graphics and compute", NULL, 'R', t_queue},
    {"core-features", "independentBlend, fragment/vertex stores and atomics, imageCubeArray, shaderClipDistance, "
                      "fullDrawIndexUint32", NULL, 'R', t_core_features},
    {"demote", "shaderDemoteToHelperInvocation (discard keeps derivatives, as on the console)", NULL, 'R', t_demote},
    {"bc-textures", "textureCompressionBC (the game's BC1-BC7 textures)",
     "none yet: BC textures would need a decode (not written; refused)", 'R', t_bc},
    // Measured: NVIDIA and lavapipe have it. AMD, Intel and Mesa's hardware drivers: not tested. Without it pools are
    // copies (needs the host's write tracking: Windows; docs/dev/reference/vk-caps.md#host-import)
    {"push-descriptors", "VK_KHR_push_descriptor", "allocate a descriptor set from the submission pool", 'O', t_push_descriptors},
    {"graphics-libraries", "VK_EXT_graphics_pipeline_library with fast linking",
     "create complete pipelines from the recorded draw states", 'O', t_fast_link},
    {"pipeline-cache-control", "pipelineCreationCacheControl",
     "use complete pipelines without speculative library restoration at boot", 'O', t_cache_control},
    {"host-import", "VK_EXT_external_memory_host with an alignment of 64 KiB or less (the game's pools read in place)",
     "pools are device copies: the CPU's writes uploaded at each job, the GPU's written back at its end "
     "(vk-memory.md#copy-mode)", 'O', t_host_import},
    {"depth-clip-control", "VK_EXT_depth_clip_control (NVN's -1..1 depth)",
     "the last vertex stage converts -1..1 clip depth to 0..1", 'O', t_clip},
    {"custom-border-color", "VK_EXT_custom_border_color without format",
     "border colours become the closest of transparent black, opaque black, opaque white", 'O', t_border},
    {"robustness2", "VK_EXT_robustness2 robustBufferAccess2 (a read past a binding gives zero, as the console's "
                    "constant banks)", "robustBufferAccess: reads past a binding stay inside it (not zero)", 'O',
     t_robust2},
    {"index-uint8", "VK_EXT_index_type_uint8", "8-bit indices widened to 16 bits on the replay thread", 'O', t_u8},
    // vk-backend.md#indirect-draws: the stadium's tessellated grass
    {"multi-draw-indirect", "multiDrawIndirect (several records in one indirect draw)",
     "one indirect draw command per record", 'O', t_multi_draw},
    {"draw-indirect-first-instance", "drawIndirectFirstInstance (an indirect record's base instance)",
     "a record's base instance must be 0 there: the arguments are the GPU's, not checked (logged once at the first "
     "indirect draw)", 'O', t_ind_first},
    {"draw-indirect-count", "drawIndirectCount (Vulkan 1.2: the number of indirect draws from GPU memory)",
     "MultiDraw...IndirectCount draws are not drawn (logged)", 'O', t_ind_count},
    {"device-fault", "VK_EXT_device_fault (what the driver says when the GPU is lost)",
     "a lost GPU is reported without the driver's fault addresses", 'O', t_fault},
    {"nv-diagnostics", "VK_NV_device_diagnostics_config (with --vk-serial: shader error details in a lost GPU's dump)",
     "a lost GPU's dump has no shader error details", 'O', t_nvdiag},
    {"fsr-matrix", "cooperative matrix", "AMD selects from the available implementations", 'O', t_fsr_matrix},
    {"fsr-matrix-fp8", "FP8 cooperative matrix", "AMD selects from the available implementations", 'O', t_fsr_fp8},
    {"fsr-derivatives", "compute shader derivatives", "AMD selects from the available implementations", 'O', t_fsr_derivatives},
    {"fsr-storage", "RGBA16 UNORM storage-image load", "original scene rendering", 'O', t_fsr_storage},
    {"driver-latency", "driver frame pacing", "own pacing", 'O', t_latency},
    {"ngx-candidate", "NVIDIA adapter eligible for NGX probing", "original scene rendering", 'O', t_ngx},
    {"swapchain", "VK_KHR_swapchain (a window)", "off-screen only (no window)", 'O', t_swapchain},
    {"memory-budget", "VK_EXT_memory_budget (the driver's usage and budget per memory heap)",
     "the memory account shows what the back end holds without the driver's own count; budgets are the heaps' sizes",
     'O', t_budget},
    {"memory-priority", "VK_EXT_memory_priority (which device memory stays in video memory when it is full)",
     "the system chooses what leaves video memory when it is full", 'O', t_priority},
    {"r11-blit-dst", "R11G11B10F as a blit destination",
     "draw filtered 2D copies into the packed colour view", 'O', t_r11_blit},
    {"d24s8", "D24_UNORM_S8_UINT as depth attachment and sampled",
     "D32_SFLOAT_S8_UINT (depth values keep their meaning; depth bias steps differ)", 'O', t_d24s8},
    {"depth-blit", "the scene's depth format (the d24s8 row's) as a blit source and destination",
     "an upscaler's quality below native gives the scene as the game draws it, at the output size and without the "
     "upscaler's jitter (the reduced view's depth would be restored by a blit); native is unaffected", 'O', t_depth_blit},
    {"geometry-shader", "geometryShader", "draws whose program has a geometry stage are skipped (logged)", 'O',
     t_geometry},
    {"tessellation", "tessellationShader", "draws whose program has tessellation stages are skipped (logged)", 'O',
     t_tess},
    {"float64", "shaderFloat64", "shaders that need it are refused (logged by key)", 'O', t_float64},
    {"int64", "shaderInt64", "shaders that need it are refused (logged by key)", 'O', t_int64},
    {"int16", "shaderInt16", "shaders that need it are refused (logged by key)", 'O', t_int16},
    {"anisotropy", "samplerAnisotropy", "anisotropic filtering off", 'O', t_aniso},
    {"depth-bounds", "depthBounds", "the depth bounds test is off", 'O', t_depth_bounds},
    {"logic-op", "logicOp", "logic operations are drawn as COPY (logged)", 'O', t_logic_op},
    {"dual-source-blend", "dualSrcBlend", "SRC1 blend factors become SRC (logged)", 'O', t_dual_src},
    {"wide-lines", "wideLines", "lines are 1 pixel wide", 'O', t_wide_lines},
    // Only the 4 compute programs that use storage images need these (3 read, 4 write: rendering.md); a device
    // without one refuses just those programs (vk_caps_need), not the whole device
    {"storage-image-read-without-format", "shaderStorageImageReadWithoutFormat (storage images read without a format)",
     "the compute programs that read one are refused (logged by key)", 'O', t_storage_read_fmt},
    {"storage-image-write-without-format", "shaderStorageImageWriteWithoutFormat (storage images written without a "
                                           "format)", "the compute programs that write one are refused (logged by key)",
     'O', t_storage_write_fmt},
    {"subgroup-size-control", "subgroupSizeControl (request a 32-lane subgroup)",
     "warp programs require a minimum subgroup size of at least 32 lanes", 'O',
     t_subgroup},
};

int vk_caps_probe(VkPhysicalDevice pd, VkCaps *caps, char *why, unsigned cap) {
    Probe p;
    probe_read(pd, &p);
    memset(caps, 0, sizeof *caps);
    caps->api = p.p.properties.apiVersion;
    caps->limits = p.p.properties.limits;
    uint32_t vmax = (uint32_t)cfg_int("vk-viewport-max");   // debugging: a smaller viewport limit (vk-caps.md)
    for (int k = 0; vmax && k < 2; k++)
        if (caps->limits.maxViewportDimensions[k] > vmax) caps->limits.maxViewportDimensions[k] = vmax;
    if (vmax && caps->limits.viewportBoundsRange[1] > 2.0f * (float)vmax)   // the least Vulkan allows with that limit
        caps->limits.viewportBoundsRange[0] = -2.0f * (float)vmax, caps->limits.viewportBoundsRange[1] = 2.0f * (float)vmax - 1;
    caps->feat = p.f.features;
    caps->draw_params = p.f11.shaderDrawParameters;
    caps->output_layer = p.f12.shaderOutputLayer, caps->output_viewport = p.f12.shaderOutputViewportIndex;
    caps->discrete = p.p.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    caps->integrated = p.p.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    int ok = 1;
    for (size_t i = 0; i < sizeof ROWS / sizeof *ROWS; i++) {
        if (ROWS[i].test(pd, &p, caps) || ROWS[i].kind != 'R') continue;
        if (ok) snprintf(why, cap, "%s lacks %s", p.p.properties.deviceName, ROWS[i].what);
        ok = 0;
        if (i == 0) break;   // nothing else can be read from a pre-1.3 device
    }
    free(p.ext);
    return ok;
}

void vk_caps_log(const VkCaps *c) {
    // The rows' results again from the filled caps (the probe is gone): one line per optional row.
    struct { const char *name; int on; } r[] = {
        {"graphics-libraries", c->fast_link},
        {"pipeline-cache-control", c->cache_control},
        {"push-descriptors", c->max_push_descriptors != 0}, {"host-import", c->host_import}, {"depth-clip-control", c->depth_clip_control},
        {"custom-border-color", c->custom_border}, {"robustness2", c->robust2}, {"index-uint8", c->index_u8},
        {"multi-draw-indirect", c->multi_draw_indirect}, {"draw-indirect-first-instance", c->indirect_first_instance},
        {"draw-indirect-count", c->draw_indirect_count},
        {"device-fault", c->device_fault}, {"nv-diagnostics", c->nv_diag},
        {"fsr-matrix", c->fsr_matrix}, {"fsr-matrix-fp8", c->fsr_matrix_fp8}, {"fsr-derivatives", c->fsr_derivatives},
        {"fsr-storage", c->fsr_storage},
        {"ngx-candidate", c->ngx_candidate}, {"swapchain", c->swapchain}, {"memory-budget", c->memory_budget},
        {"memory-priority", c->memory_priority}, {"d24s8", c->d24s8}, {"depth-blit", c->depth_blit}, {"geometry-shader", c->geometry},
        {"r11-blit-dst", c->r11_blit_dst}, {"tessellation", c->tess}, {"float64", c->float64}, {"int64", c->int64}, {"int16", c->int16},
        {"anisotropy", c->aniso}, {"depth-bounds", c->depth_bounds}, {"logic-op", c->logic_op},
        {"dual-source-blend", c->dual_src}, {"wide-lines", c->wide_lines},
        {"storage-image-read-without-format", c->storage_read_wo_format},
        {"storage-image-write-without-format", c->storage_write_wo_format},
        {"subgroup-size-control", c->subgroup_ctl},
    };
    for (size_t i = 0; i < sizeof r / sizeof *r; i++) {
        const char *fb = "";
        for (size_t k = 0; k < sizeof ROWS / sizeof *ROWS; k++)
            if (!strcmp(ROWS[k].name, r[i].name)) fb = ROWS[k].fallback;
        if (r[i].on) rt_log("vk caps: %s: yes", r[i].name);
        else rt_log("vk caps: %s: no -> %s", r[i].name, fb);
    }
    rt_log("vk caps: subgroups %u lanes (%u-%u, size control stages %#x, operations %#x, stages %#x); import alignment "
           "%llu; uniform range %u, storage range %u, per-stage sampled images %u, storage buffers %u, bound sets %u; viewports %u x %u "
           "(bounds %g..%g)",
           c->subgroup_size, c->subgroup_min, c->subgroup_max, c->subgroup_req_stages, c->subgroup_ops,
           c->subgroup_stages, (unsigned long long)c->import_align, c->limits.maxUniformBufferRange,
           c->limits.maxStorageBufferRange, c->limits.maxPerStageDescriptorSampledImages,
           c->limits.maxPerStageDescriptorStorageBuffers, c->limits.maxBoundDescriptorSets,
           c->limits.maxViewportDimensions[0], c->limits.maxViewportDimensions[1], c->limits.viewportBoundsRange[0],
           c->limits.viewportBoundsRange[1]);
}

// ---- what the device is created with: every feature the table found and the shaders may use.
static VkPhysicalDeviceFeatures2 g_f;
static VkPhysicalDeviceVulkan11Features g_f11;
static VkPhysicalDeviceVulkan12Features g_f12;
static VkPhysicalDeviceVulkan13Features g_f13;
static VkPhysicalDeviceDepthClipControlFeaturesEXT g_clip;
static VkPhysicalDeviceCustomBorderColorFeaturesEXT g_border;
static VkPhysicalDeviceRobustness2FeaturesEXT g_robust2;
static VkPhysicalDeviceIndexTypeUint8FeaturesEXT g_u8;
static VkPhysicalDeviceFaultFeaturesEXT g_fault;
static VkDeviceDiagnosticsConfigCreateInfoNV g_nvdiag;
static VkPhysicalDeviceCooperativeMatrixFeaturesKHR g_matrix;
static VkPhysicalDeviceShaderFloat8FeaturesEXT g_fp8;
static VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR g_derivatives;
static VkPhysicalDevicePresentIdFeaturesKHR g_ids;
static VkPhysicalDeviceAntiLagFeaturesAMD g_anti;
static VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT g_libraries;
static VkPhysicalDeviceMemoryPriorityFeaturesEXT g_priority;
static VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT g_pageable;
static const char *g_ext[32];

void vk_caps_device_setup(VkPhysicalDevice pd, const VkCaps *caps, int fsr, const char ***ext, uint32_t *n_ext, void **features) {
    Probe p;
    probe_read(pd, &p);
    uint32_t n = 0;
    if (caps->swapchain && g_vk.windowed) g_ext[n++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (caps->max_push_descriptors) g_ext[n++] = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    if (caps->host_import) g_ext[n++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    void *chain = NULL;
    g_f13 = p.f13, g_f12 = p.f12, g_f11 = p.f11, g_f = p.f;
    // Off: features that cost on every draw and that no translated shader asks for.
    // robustBufferAccess2 needs robustBufferAccess on as well (VUID-VkPhysicalDeviceRobustness2FeaturesKHR-04000)
    g_f.features.robustBufferAccess = caps->feat.robustBufferAccess;
    g_f.features.sparseBinding = g_f.features.sparseResidencyBuffer = g_f.features.sparseResidencyImage2D = 0;
    g_f.features.sparseResidencyImage3D = g_f.features.sparseResidencyAliased = 0;
    g_f.features.sparseResidency2Samples = g_f.features.sparseResidency4Samples = 0;
    g_f.features.sparseResidency8Samples = g_f.features.sparseResidency16Samples = 0;
    g_f.features.inheritedQueries = g_f.features.pipelineStatisticsQuery = 0;
    g_f12.bufferDeviceAddressCaptureReplay = g_f12.bufferDeviceAddressMultiDevice = 0;
    g_f13.robustImageAccess = 0;
    g_f13.inlineUniformBlock = g_f13.descriptorBindingInlineUniformBlockUpdateAfterBind = 0;
    g_f13.privateData = 0;
#define LINK(s)                                                                                                        \
    s.pNext = chain;                                                                                                   \
    chain = &s;
    if (g_vk.windowed && caps->swapchain && caps->latency == VK_LAT_REFLEX) {
        g_ext[n++] = VK_NV_LOW_LATENCY_2_EXTENSION_NAME;
        g_ext[n++] = VK_KHR_PRESENT_ID_EXTENSION_NAME;
        g_ids = p.ids;
        LINK(g_ids)
    }
    if (g_vk.windowed && caps->swapchain && caps->latency == VK_LAT_ANTI) {
        g_ext[n++] = VK_AMD_ANTI_LAG_EXTENSION_NAME;
        g_anti = p.anti;
        LINK(g_anti)
    }
    if (fsr && caps->fsr_matrix) {
        g_ext[n++] = VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME;
        g_matrix = p.matrix;
        g_matrix.cooperativeMatrixRobustBufferAccess = VK_FALSE;
        LINK(g_matrix)
    }
    if (fsr && caps->fsr_matrix_fp8) {
        g_ext[n++] = VK_EXT_SHADER_FLOAT8_EXTENSION_NAME;
        g_fp8 = p.fp8;
        LINK(g_fp8)
    }
    if (fsr && caps->fsr_derivatives) {
        g_ext[n++] = VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME;
        g_derivatives = p.derivatives;
        LINK(g_derivatives)
    }
    if (caps->fast_link && cfg_bool("vk-program-libraries")) {
        g_ext[n++] = VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME;
        g_ext[n++] = VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME;
        g_libraries = p.libraries;
        LINK(g_libraries)
    }
    if (caps->depth_clip_control) {
        g_ext[n++] = VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME;
        g_clip = (VkPhysicalDeviceDepthClipControlFeaturesEXT){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT,
                                                              NULL, VK_TRUE};
        LINK(g_clip)
    }
    if (caps->custom_border) {
        g_ext[n++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
        g_border = (VkPhysicalDeviceCustomBorderColorFeaturesEXT){
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT, NULL, VK_TRUE, VK_TRUE};
        LINK(g_border)
    }
    if (caps->robust2) {
        g_ext[n++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
        g_robust2 = (VkPhysicalDeviceRobustness2FeaturesEXT){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
                                                            NULL, VK_TRUE, VK_FALSE, (VkBool32)caps->null_descriptor};
        LINK(g_robust2)
    }
    if (caps->index_u8) {
        g_ext[n++] = VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME;
        g_u8 = (VkPhysicalDeviceIndexTypeUint8FeaturesEXT){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT,
                                                          NULL, VK_TRUE};
        LINK(g_u8)
    }
    if (caps->memory_budget) g_ext[n++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
    if (caps->memory_priority && cfg_bool("vk-mem-priority")) {
        g_ext[n++] = VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME;
        g_priority = (VkPhysicalDeviceMemoryPriorityFeaturesEXT){
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT, NULL, VK_TRUE};
        LINK(g_priority)
        if (caps->memory_pageable) {
            g_ext[n++] = VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME;
            g_pageable = (VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT){
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT, NULL, VK_TRUE};
            LINK(g_pageable)
        }
    }
    if (caps->device_fault) {
        g_ext[n++] = VK_EXT_DEVICE_FAULT_EXTENSION_NAME;
        g_fault = (VkPhysicalDeviceFaultFeaturesEXT){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT, NULL, VK_TRUE,
                                                     caps->fault_binary ? VK_TRUE : VK_FALSE};
        LINK(g_fault)
    }
    if (caps->nv_diag && g_vkcfg.serial) {   // debugging only: it slows every submission
        g_ext[n++] = VK_NV_DEVICE_DIAGNOSTICS_CONFIG_EXTENSION_NAME;
        g_nvdiag = (VkDeviceDiagnosticsConfigCreateInfoNV){
            VK_STRUCTURE_TYPE_DEVICE_DIAGNOSTICS_CONFIG_CREATE_INFO_NV, NULL,
            VK_DEVICE_DIAGNOSTICS_CONFIG_ENABLE_SHADER_DEBUG_INFO_BIT_NV |
                VK_DEVICE_DIAGNOSTICS_CONFIG_ENABLE_RESOURCE_TRACKING_BIT_NV};   // no shader error reporting: it
        // turns errors the hardware otherwise ignores (out-of-range workgroup reads) into a lost GPU
        LINK(g_nvdiag)
    }
    g_f13.pNext = chain;
    g_f12.pNext = &g_f13;
    g_f11.pNext = &g_f12;
    g_f.pNext = &g_f11;
#undef LINK
    free(p.ext);
    *ext = g_ext;
    *n_ext = n;
    *features = &g_f;
}

// SPIR-V 1.6 permits varying subgroup sizes. The translator splits wide subgroups into logical warps
// but cannot join two narrow ones. A required size also limits the compute workgroup (VUID 02756).
// doc: docs/dev/reference/vk-caps.md#shader-needs
VkWarpMode vk_caps_warp_mode(const VkCaps *c, uint32_t stage, const uint32_t wg[3]) {
    if (!(c->subgroup_stages & stage)) return WARP_UNAVAILABLE;
    uint32_t lo = c->subgroup_min, hi = c->subgroup_max;
    int native = lo >= 32 && hi >= lo && hi <= 128;
    if (lo == 32 && hi == 32) return WARP_NATIVE;
    if (c->subgroup_ctl && (c->subgroup_req_stages & stage) && lo <= 32 && hi >= 32) {
        if (stage != VK_SHADER_STAGE_COMPUTE_BIT || !wg ||
            (uint64_t)wg[0] * wg[1] * wg[2] <= 32ull * c->max_compute_subgroups)
            return WARP_PIN_32;
    }
    return native ? WARP_NATIVE : WARP_UNAVAILABLE;
}

// Shader needs (sm86-interface.md#needs): Vulkan feature names, subgroup operation classes, 32 lanes, quad lanes and
// per-stage limits ("maxPerStageDescriptorSampledImages>=30").
int vk_caps_need(const VkCaps *c, const char *need, uint32_t stage) {
    static const struct { const char *name; uint32_t bit; } OPS[] = {
        {"basic", VK_SUBGROUP_FEATURE_BASIC_BIT}, {"vote", VK_SUBGROUP_FEATURE_VOTE_BIT},
        {"arithmetic", VK_SUBGROUP_FEATURE_ARITHMETIC_BIT}, {"ballot", VK_SUBGROUP_FEATURE_BALLOT_BIT},
        {"shuffle", VK_SUBGROUP_FEATURE_SHUFFLE_BIT}, {"shuffle_relative", VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT},
        {"clustered", VK_SUBGROUP_FEATURE_CLUSTERED_BIT}, {"quad", VK_SUBGROUP_FEATURE_QUAD_BIT},
    };
    if (!strncmp(need, "subgroup:", 9)) {
        if (!(c->subgroup_stages & stage)) return 0;
        if (!strcmp(need + 9, "quad") && !c->quad_all_stages &&
            !(stage & (VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT))) return 0;
        for (size_t i = 0; i < sizeof OPS / sizeof *OPS; i++)
            if (!strcmp(need + 9, OPS[i].name)) return (c->subgroup_ops & OPS[i].bit) != 0;
        return 0;
    }
    if (!strcmp(need, "quad_lanes"))
        return (c->subgroup_ops & VK_SUBGROUP_FEATURE_QUAD_BIT) && (c->subgroup_stages & stage);
    if (!strcmp(need, "warp32")) return vk_caps_warp_mode(c, stage, NULL) != WARP_UNAVAILABLE;
    const char *ge = strstr(need, ">=");
    if (ge) {
        long want = strtol(ge + 2, NULL, 10);
        size_t n = (size_t)(ge - need);
        struct { const char *name; uint32_t have; } L[] = {
            {"maxPerStageDescriptorSampledImages", c->limits.maxPerStageDescriptorSampledImages},
            {"maxPerStageDescriptorStorageBuffers", c->limits.maxPerStageDescriptorStorageBuffers},
            {"maxPerStageDescriptorUniformBuffers", c->limits.maxPerStageDescriptorUniformBuffers},
            {"maxPerStageDescriptorStorageImages", c->limits.maxPerStageDescriptorStorageImages},
            {"maxPerStageDescriptorSamplers", c->limits.maxPerStageDescriptorSamplers},
            {"maxVertexOutputComponents", c->limits.maxVertexOutputComponents},
            {"maxGeometryInputComponents", c->limits.maxGeometryInputComponents},
            {"maxGeometryOutputComponents", c->limits.maxGeometryOutputComponents},
            {"maxGeometryTotalOutputComponents", c->limits.maxGeometryTotalOutputComponents},
            {"maxGeometryOutputVertices", c->limits.maxGeometryOutputVertices},
            {"maxFragmentInputComponents", c->limits.maxFragmentInputComponents},
            {"maxTessellationControlPerVertexInputComponents", c->limits.maxTessellationControlPerVertexInputComponents},
            {"maxTessellationControlPerVertexOutputComponents", c->limits.maxTessellationControlPerVertexOutputComponents},
            {"maxTessellationEvaluationInputComponents", c->limits.maxTessellationEvaluationInputComponents},
            {"maxTessellationEvaluationOutputComponents", c->limits.maxTessellationEvaluationOutputComponents},
        };
        for (size_t i = 0; i < sizeof L / sizeof *L; i++)
            if (strlen(L[i].name) == n && !strncmp(need, L[i].name, n)) return (long)L[i].have >= want;
        return -1;   // a limit this table does not name: logged, left to the driver (as an unknown feature)
    }
    struct { const char *name; int on; } F[] = {
        {"shaderFloat64", c->float64}, {"shaderInt64", c->int64}, {"shaderInt16", c->int16},
        {"geometryShader", c->geometry}, {"tessellationShader", c->tess},
        {"shaderStorageImageReadWithoutFormat", c->storage_read_wo_format},
        {"shaderStorageImageWriteWithoutFormat", c->storage_write_wo_format},
        {"shaderDemoteToHelperInvocation", c->demote},
        {"shaderDrawParameters", c->draw_params}, {"shaderOutputLayer", c->output_layer},
        {"shaderOutputViewportIndex", c->output_viewport},
        {"shaderImageGatherExtended", c->feat.shaderImageGatherExtended},
        {"shaderStorageImageMultisample", c->feat.shaderStorageImageMultisample},
        {"shaderClipDistance", c->feat.shaderClipDistance}, {"shaderCullDistance", c->feat.shaderCullDistance},
        {"imageCubeArray", c->feat.imageCubeArray}, {"sampleRateShading", c->feat.sampleRateShading},
        {"shaderResourceResidency", c->feat.shaderResourceResidency},
        {"shaderResourceMinLod", c->feat.shaderResourceMinLod},
        {"shaderStorageImageExtendedFormats", c->feat.shaderStorageImageExtendedFormats},
        {"multiViewport", c->feat.multiViewport},
        {"shaderTessellationAndGeometryPointSize", c->feat.shaderTessellationAndGeometryPointSize},
    };
    for (size_t i = 0; i < sizeof F / sizeof *F; i++)
        if (!strcmp(need, F[i].name)) return F[i].on;
    return -1;   // a need this table does not know: the caller logs it (once per name) and lets the driver decide
}

// The workgroup a compute program declares is a need no program lists (the translator writes it as a LocalSize): the
// device must allow its size, each side and its shared memory. Vulkan guarantees 128 invocations, 128 x 128 x 64 and
// 16 KiB; the game's programs use up to 32 x 32 (1,024) and 1,024 bytes (game/rendering.md).
// doc: docs/dev/reference/vk-caps.md#shader-needs
int vk_caps_compute_fits(const VkCaps *c, const uint32_t wg[3], uint32_t shared_bytes, char *why, size_t cap) {
    const VkPhysicalDeviceLimits *l = &c->limits;
    uint64_t inv = (uint64_t)wg[0] * wg[1] * wg[2];
    for (int k = 0; k < 3; k++)
        if (wg[k] > l->maxComputeWorkGroupSize[k])
            return snprintf(why, cap, "the GPU's compute workgroup is at most %u wide on axis %d (this shader's local size "
                            "is %u x %u x %u)", l->maxComputeWorkGroupSize[k], k, wg[0], wg[1], wg[2]), 0;
    if (inv > l->maxComputeWorkGroupInvocations)
        return snprintf(why, cap, "the GPU runs at most %u invocations in a compute workgroup (this shader's local size "
                        "is %u x %u x %u)", l->maxComputeWorkGroupInvocations, wg[0], wg[1], wg[2]), 0;
    if (shared_bytes > l->maxComputeSharedMemorySize)
        return snprintf(why, cap, "the GPU's compute shared memory is %u bytes (this shader uses %u)",
                        l->maxComputeSharedMemorySize, shared_bytes), 0;
    return 1;
}
