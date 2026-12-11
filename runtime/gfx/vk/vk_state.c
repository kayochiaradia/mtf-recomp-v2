// NVN state objects as the driver lays them out, and NVN enums as Vulkan's. doc: docs/dev/reference/vk-backend.md#state
//
// The game binds state objects by value (BindBlendState "b8", BindColorState "b4", ...): the bytes are the console
// driver's own encoding, which its Set* functions write. The table below says where each field is; it was measured by
// running the game's own driver (`tools/survey/nvn_state_layout.py`, which also checks this table against the driver).
#include <string.h>

#include "vk_int.h"

typedef struct { uint8_t obj, field; uint16_t bit; uint8_t width; } Field;
static const Field FIELDS[] = {
    {VKS_BLEND, VKS_BLEND_TARGET, 0, 3},       {VKS_BLEND, VKS_BLEND_ADVANCED, 8, 2},
    {VKS_BLEND, VKS_BLEND_EQ, 24, 3},          {VKS_BLEND, VKS_BLEND_EQ_A, 28, 3},
    {VKS_BLEND, VKS_BLEND_SRC, 32, 7},         {VKS_BLEND, VKS_BLEND_DST, 40, 7},
    {VKS_BLEND, VKS_BLEND_SRC_A, 48, 7},       {VKS_BLEND, VKS_BLEND_DST_A, 56, 7},
    {VKS_COLOR, VKS_COLOR_BLEND_MASK, 8, 8},   {VKS_COLOR, VKS_COLOR_LOGIC_OP, 16, 4},
    {VKS_COLOR, VKS_COLOR_ALPHA_FUNC, 24, 4},
    {VKS_DS, VKS_DS_DEPTH_TEST, 0, 1},         {VKS_DS, VKS_DS_DEPTH_WRITE, 1, 1},
    {VKS_DS, VKS_DS_STENCIL_TEST, 2, 1},       {VKS_DS, VKS_DS_DEPTH_FUNC, 4, 4},
    {VKS_DS, VKS_DS_FRONT_FUNC, 32, 4},        {VKS_DS, VKS_DS_FRONT_FAIL, 36, 4},
    {VKS_DS, VKS_DS_FRONT_PASS, 40, 4},        {VKS_DS, VKS_DS_FRONT_DFAIL, 44, 4},
    {VKS_DS, VKS_DS_BACK_FUNC, 48, 4},         {VKS_DS, VKS_DS_BACK_FAIL, 52, 4},
    {VKS_DS, VKS_DS_BACK_PASS, 56, 4},         {VKS_DS, VKS_DS_BACK_DFAIL, 60, 4},
    {VKS_MS, VKS_MS_ENABLE, 0, 1},             {VKS_MS, VKS_MS_A2C, 1, 1},
    {VKS_MS, VKS_MS_SAMPLES, 8, 5},            {VKS_MS, VKS_MS_RASTER_SAMPLES, 15, 5},
    {VKS_POLY, VKS_POLY_CULL, 0, 2},           {VKS_POLY, VKS_POLY_FRONT_CCW, 2, 1},
    {VKS_POLY, VKS_POLY_MODE, 3, 2},           {VKS_POLY, VKS_POLY_OFFSET, 15, 3},
    {VKS_VATTR, VKS_VATTR_STREAM, 0, 4},       {VKS_VATTR, VKS_VATTR_OFFSET, 7, 14},
    {VKS_VATTR, VKS_VATTR_FORMAT, 21, 8},
    {VKS_VSTREAM, VKS_VSTREAM_STRIDE, 0, 12},  {VKS_VSTREAM, VKS_VSTREAM_DIVISOR, 32, 17},
    {VKS_SAMPLER, VKS_SMP_WRAP_S, 288, 4},     {VKS_SAMPLER, VKS_SMP_WRAP_T, 292, 4},
    {VKS_SAMPLER, VKS_SMP_WRAP_R, 296, 4},     {VKS_SAMPLER, VKS_SMP_REDUCTION, 300, 4},
    {VKS_SAMPLER, VKS_SMP_MIN, 304, 4},        {VKS_SAMPLER, VKS_SMP_MAG, 308, 4},
    {VKS_SAMPLER, VKS_SMP_COMPARE_MODE, 312, 2}, {VKS_SAMPLER, VKS_SMP_COMPARE_FUNC, 314, 4},
};

uint32_t vk_state_field(int field, const uint8_t *bytes) {
    for (size_t i = 0; i < sizeof FIELDS / sizeof *FIELDS; i++) {
        const Field *f = &FIELDS[i];
        if (f->field != field) continue;
        uint64_t w = 0;
        unsigned byte = f->bit / 8, shift = f->bit % 8, n = (shift + f->width + 7) / 8;
        memcpy(&w, bytes + byte, n);
        return (uint32_t)(w >> shift) & ((1u << f->width) - 1);
    }
    rt_fatal("vk: state field %d has no row in vk_state.c", field);
}

// ---- NVN enums -> Vulkan, one table each (index: the NVN value)
VkBlendOp vk_state_blend_op(int nvn) {
    static const VkBlendOp T[] = {VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT,
                                  VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
    return nvn >= 0 && nvn < 6 ? T[nvn] : VK_BLEND_OP_ADD;
}

VkBlendFactor vk_state_blend_factor(int nvn) {
    static const struct { uint8_t nvn; VkBlendFactor vk; } T[] = {
        {0x01, VK_BLEND_FACTOR_ZERO}, {0x02, VK_BLEND_FACTOR_ONE}, {0x03, VK_BLEND_FACTOR_SRC_COLOR},
        {0x04, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR}, {0x05, VK_BLEND_FACTOR_SRC_ALPHA},
        {0x06, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA}, {0x07, VK_BLEND_FACTOR_DST_ALPHA},
        {0x08, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA}, {0x09, VK_BLEND_FACTOR_DST_COLOR},
        {0x0A, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR}, {0x0B, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE},
        {0x10, VK_BLEND_FACTOR_SRC1_COLOR}, {0x11, VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR},
        {0x12, VK_BLEND_FACTOR_SRC1_ALPHA}, {0x13, VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA},
        {0x61, VK_BLEND_FACTOR_CONSTANT_COLOR}, {0x62, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR},
        {0x63, VK_BLEND_FACTOR_CONSTANT_ALPHA}, {0x64, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA},
    };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++)
        if (T[i].nvn == nvn) return T[i].vk;
    return VK_BLEND_FACTOR_ONE;
}

// NEVER 1 .. ALWAYS 8 (depth, stencil, alpha and sampler comparisons share the order)
VkCompareOp vk_state_compare(int nvn) {
    return nvn >= 1 && nvn <= 8 ? (VkCompareOp)(nvn - 1) : VK_COMPARE_OP_ALWAYS;
}

VkStencilOp vk_state_stencil_op(int nvn) {
    static const VkStencilOp T[] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE,
                                    VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP,
                                    VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP,
                                    VK_STENCIL_OP_DECREMENT_AND_WRAP};
    return nvn >= 0 && nvn < 9 ? T[nvn] : VK_STENCIL_OP_KEEP;
}

VkLogicOp vk_state_logic_op(int nvn) {
    static const VkLogicOp T[16] = {
        VK_LOGIC_OP_CLEAR, VK_LOGIC_OP_AND, VK_LOGIC_OP_AND_REVERSE, VK_LOGIC_OP_COPY, VK_LOGIC_OP_AND_INVERTED,
        VK_LOGIC_OP_NO_OP, VK_LOGIC_OP_XOR, VK_LOGIC_OP_OR, VK_LOGIC_OP_NOR, VK_LOGIC_OP_EQUIVALENT, VK_LOGIC_OP_INVERT,
        VK_LOGIC_OP_OR_REVERSE, VK_LOGIC_OP_COPY_INVERTED, VK_LOGIC_OP_OR_INVERTED, VK_LOGIC_OP_NAND, VK_LOGIC_OP_SET};
    return T[nvn & 15];
}

// NVNdrawPrimitive. LINE_LOOP, QUADS, QUAD_STRIP and POLYGON have no Vulkan topology: -1 (the draw is logged and
// skipped; the game draws none of them in the captured run).
VkPrimitiveTopology vk_state_topology(int nvn, int *restart_ok) {
    static const int T[] = {
        VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, -1, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
        -1, -1, -1, VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY,
        VK_PRIMITIVE_TOPOLOGY_PATCH_LIST};
    int t = nvn >= 0 && nvn < 15 ? T[nvn] : -1;
    // Vulkan allows primitive restart on list topologies only with an extension: on strips and fans it is core.
    if (restart_ok)
        *restart_ok = t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
                      t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN || t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY ||
                      t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    return (VkPrimitiveTopology)t;
}

// The class a pipeline is made for (Vulkan 1.3's dynamic topology may change within it).
VkPrimitiveTopology vk_state_topology_class(VkPrimitiveTopology t) {
    switch ((int)t) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
    case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
    case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

VkFormat vk_state_vertex_format(int nvn) {
    const VkFmt *f = vk_format(nvn);
    return f->vertex;
}

static const VkFilter FILTER[2] = {VK_FILTER_NEAREST, VK_FILTER_LINEAR};
VkSamplerAddressMode vk_state_wrap(int nvn, int *border, int *approx) {
    *border = *approx = 0;
    switch (nvn) {
    case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case 6: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 5: return *border = 1, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case 3: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    case 7: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    // CLAMP (GL's clamp, half texel of border), MIRROR_CLAMP and MIRROR_CLAMP_TO_BORDER: no Vulkan mode
    case 0: return *approx = 1, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case 2: return *approx = 1, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    case 4: return *approx = 1, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default: return *approx = 1, VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

VkFilter vk_state_filter(int nvn_mag) { return FILTER[nvn_mag & 1]; }

// NVNminFilter: NEAREST, LINEAR, then the four mipmapped forms. mip: 0 no mipmaps (lod clamped to the base level).
VkFilter vk_state_min_filter(int nvn, VkSamplerMipmapMode *mode, int *mip) {
    static const struct { VkFilter f; VkSamplerMipmapMode m; int mip; } T[6] = {
        {VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST, 0}, {VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST, 0},
        {VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST, 1}, {VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST, 1},
        {VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_LINEAR, 1},  {VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR, 1}};
    int i = nvn >= 0 && nvn < 6 ? nvn : 1;
    *mode = T[i].m, *mip = T[i].mip;
    return T[i].f;
}

// doc: docs/dev/reference/vk-caps.md#vertex-bindings
uint32_t vk_state_used_streams(const VkGfxKey *k) {
    uint32_t used = 0;
    for (int loc = 0; loc < 16; loc++)
        if (k->vattr[loc] && vk_state_field(VKS_VATTR_FORMAT, (const uint8_t *)&k->vattr[loc]))
            used |= 1u << (vk_state_field(VKS_VATTR_STREAM, (const uint8_t *)&k->vattr[loc]) & 15);
    return used;
}

uint32_t vk_state_default_binding(uint32_t used, uint32_t max_bindings) {
    if (max_bindings > 16) return 16;   // every NVN stream is below 16: a binding of its own, as before this check
    for (uint32_t b = 0; b < max_bindings; b++)
        if (!(used >> b & 1)) return b;
    return max_bindings;
}

// doc: docs/dev/reference/vk-caps.md#state-limits
float vk_state_lod_bias(float bias, float limit) {
    if (bias != bias) return 0.0f;
    return bias > limit ? limit : bias < -limit ? -limit : bias;
}

void vk_state_depth_bounds(const float in[2], float out[2]) {
    for (int k = 0; k < 2; k++) out[k] = in[k] != in[k] ? 0.0f : in[k] < 0.0f ? 0.0f : in[k] > 1.0f ? 1.0f : in[k];
    if (out[1] < out[0]) out[1] = out[0];
}
