// Sampler states as VkSamplers, made on first use by the replay thread. doc: docs/dev/reference/vk-backend.md#samplers
//
// A sampler state is the driver's 40 bytes (vk_state.c's table has the packed fields): floats min lod, max lod, lod
// bias, max anisotropy, lod snap and the border colour at 0, 4, 8, 12, 16, 20..35; wraps, filters and the comparison
// in bytes 36..39. A shader samples a depth texture with comparison only through a Shadow sampler type, so the
// comparison is on exactly when the shader's type says so (Vulkan leaves a comparing sampler on a colour image
// undefined).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

typedef struct { uint64_t key; VkSampler s; } Entry;
static Entry *g_tab;
static uint32_t g_cap, g_n;
static uint64_t g_approx_wrap, g_border_approx, g_reduction;

static float f32(const uint8_t *b, int at) {
    float f;
    memcpy(&f, b + at, 4);
    return f;
}

static VkBorderColor nearest_border(const float c[4]) {
    if (c[3] < 0.5f) return VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    return c[0] + c[1] + c[2] < 1.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
}

static VkSampler make(uint32_t id, int shadow, int boost, float bias) {
    const uint8_t *b = gfx_sampler(id);
    if (!b) {   // 0: no sampler bound (a texture slot the draw does not use); else a state never described
        if (id) rt_log("vk sampler: sampler state %u is unknown: a default sampler is used", id);
        static const uint8_t def[40] = {0, 0, 0, 0, 0, 0, 0x7a, 0x44, [12] = 0, 0, 0x80, 0x3f, [36] = 0x11, 0x01, 0x11, 0x08};
        b = def;
    }
    int border = 0, approx = 0, mip = 1;
    VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkSamplerAddressMode m[3];
    static const int WRAP[3] = {VKS_SMP_WRAP_S, VKS_SMP_WRAP_T, VKS_SMP_WRAP_R};
    for (int k = 0; k < 3; k++) {
        int bk, ak;
        m[k] = vk_state_wrap((int)vk_state_field(WRAP[k], b), &bk, &ak);
        border |= bk, approx |= ak;
    }
    ci.addressModeU = m[0], ci.addressModeV = m[1], ci.addressModeW = m[2];
    if (approx && !g_approx_wrap++)
        rt_log("vk sampler: a wrap mode Vulkan lacks (CLAMP or MIRROR_CLAMP*): drawn with the nearest edge mode");
    ci.magFilter = vk_state_filter((int)vk_state_field(VKS_SMP_MAG, b));
    ci.minFilter = vk_state_min_filter((int)vk_state_field(VKS_SMP_MIN, b), &ci.mipmapMode, &mip);
    ci.minLod = f32(b, 0), ci.maxLod = mip ? f32(b, 4) : 0.25f;   // 0.25: Vulkan's "no mipmaps" (spec's note)
    if (ci.maxLod < ci.minLod) ci.maxLod = ci.minLod;
    ci.mipLodBias = vk_state_lod_bias(f32(b, 8) + bias, g_vk.caps.limits.maxSamplerLodBias);
    float aniso = f32(b, 12);
    // doc: docs/dev/reference/vk-backend.md#optional-scene-quality
    if (boost && mip && ci.maxLod > 0 && ci.minFilter == VK_FILTER_LINEAR && ci.magFilter == VK_FILTER_LINEAR &&
        (m[0] == VK_SAMPLER_ADDRESS_MODE_REPEAT || m[0] == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT ||
         m[1] == VK_SAMPLER_ADDRESS_MODE_REPEAT || m[1] == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT) &&
        !vk_state_field(VKS_SMP_REDUCTION, b) && aniso < 4.f) {
        aniso = 4.f;
        static int logged;
        if (!logged) {
            rt_log("vk sampler: selective anisotropy up to 4x (limit %g)", g_vk.caps.limits.maxSamplerAnisotropy);
            logged = 1;
        }
    }
    if (aniso > 1.0f && g_vk.caps.aniso) {
        ci.anisotropyEnable = VK_TRUE;
        ci.maxAnisotropy = aniso < g_vk.caps.limits.maxSamplerAnisotropy ? aniso : g_vk.caps.limits.maxSamplerAnisotropy;
    }
    if (shadow) {
        ci.compareEnable = VK_TRUE;
        ci.compareOp = vk_state_compare((int)vk_state_field(VKS_SMP_COMPARE_FUNC, b));
    }
    if (vk_state_field(VKS_SMP_REDUCTION, b) && !g_reduction++)
        rt_log("vk sampler: a min/max reduction filter is drawn as an average (not implemented)");
    VkSamplerCustomBorderColorCreateInfoEXT cb = {VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
    if (border) {
        float c[4] = {f32(b, 20), f32(b, 24), f32(b, 28), f32(b, 32)};
        ci.borderColor = nearest_border(c);
        int exact = (c[0] == 0 || c[0] == 1) && c[0] == c[1] && c[1] == c[2] && (c[3] == 0 || c[3] == 1) &&
                    !(c[3] == 0 && c[0] == 1);
        if (!exact && g_vk.caps.custom_border) {
            memcpy(cb.customBorderColor.float32, c, 16);
            cb.format = VK_FORMAT_UNDEFINED;
            ci.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
            ci.pNext = &cb;
        } else if (!exact && !g_border_approx++) {
            rt_log("vk sampler: border colour (%g %g %g %g) drawn as the nearest standard one (no custom border colours)",
                   c[0], c[1], c[2], c[3]);
        }
    }
    VkSampler s;
    VK_CHECK(vkCreateSampler(g_vk.dev, &ci, NULL, &s));
    vk_name(VK_OBJECT_TYPE_SAMPLER, (uint64_t)s, "sampler %u%s", id, shadow ? " shadow" : "");
    return s;
}

VkSampler vk_sampler(uint32_t id, int shadow, int boost, float bias) {
    // the reduced view's bias in 64ths of a level (vk_scale_bias), one or two values in a run
    int steps = (int)lroundf(-bias * 64);
    uint64_t key = (uint64_t)(steps & 0xffff) << 40 | (uint64_t)id << 2 | (boost ? 2u : 0u) | (shadow != 0);
    if ((g_n + 1) * 2 > g_cap) {   // grow the open-addressed table
        uint32_t cap = g_cap ? g_cap * 2 : 256;
        Entry *t = calloc(cap, sizeof *t);
        for (uint32_t i = 0; i < g_cap; i++)
            if (g_tab[i].s) {
                uint32_t j = (g_tab[i].key * 0x9E3779B1u) & (cap - 1);
                while (t[j].s) j = (j + 1) & (cap - 1);
                t[j] = g_tab[i];
            }
        free(g_tab);
        g_tab = t, g_cap = cap;
    }
    uint32_t j = (key * 0x9E3779B1u) & (g_cap - 1);
    while (g_tab[j].s && g_tab[j].key != key) j = (j + 1) & (g_cap - 1);
    if (!g_tab[j].s) g_tab[j] = (Entry){key, make(id, shadow, boost, (float)-steps / 64)}, g_n++;
    return g_tab[j].s;
}

// For the trace: the state's filters, levels, bias and anisotropy as the game wrote them.
void vk_sampler_describe(uint32_t id, char *out, size_t cap) {
    const uint8_t *b = gfx_sampler(id);
    if (!b) {
        snprintf(out, cap, "unknown (the default)");
        return;
    }
    snprintf(out, cap, "min %u mag %u, lod %g..%g bias %g, anisotropy %g, wrap %u %u %u", vk_state_field(VKS_SMP_MIN, b),
             vk_state_field(VKS_SMP_MAG, b), f32(b, 0), f32(b, 4), f32(b, 8), f32(b, 12), vk_state_field(VKS_SMP_WRAP_S, b),
             vk_state_field(VKS_SMP_WRAP_T, b), vk_state_field(VKS_SMP_WRAP_R, b));
}

void vk_sampler_destroy(void) {
    for (uint32_t i = 0; i < g_cap; i++)
        if (g_tab[i].s) vkDestroySampler(g_vk.dev, g_tab[i].s, NULL);
    free(g_tab);
    rt_log("vk sampler: %u samplers made", g_n);
    g_tab = NULL, g_cap = g_n = 0;
}
