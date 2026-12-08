// Self-tests of the Vulkan back end's parts that need no GPU: what they compute, checked on made-up inputs.
//   gfx-vk-spirv      pipeline variants of a module (vk_spirv.c): a demoted input starts at (0, 0, 0, 1)
//   gfx-vk-indirect   what an indirect draw needs from the device (vk_exec_indirect.c)
// doc: docs/dev/reference/vk-pipelines.md#how-to-test-it
#include <stdlib.h>
#include <string.h>

#include "nvn/nvn.h"
#include "selftest.h"
#include "vk/vk_exec.h"

// Two modules compiled from this GLSL with glslangValidator -V --target-env vulkan1.3 (Vulkan SDK 1.4.363):
//   fragment: layout(location = 2) in vec4 a; layout(location = 0) out vec4 o; void main() { o = a; }
//   geometry: layout(triangles) in; layout(points, max_vertices = 1) out; layout(location = 5) in vec4 a[];
//             layout(location = 5) out vec4 b; void main() { b = a[1]; EmitVertex(); }
static const uint32_t FS_IN2[] = {
    0x07230203, 0x00010600, 0x0008000b, 0x0000000d, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001,
    0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000004,
    0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000b, 0x00030010, 0x00000004, 0x00000007, 0x00030003,
    0x00000002, 0x000001cc, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000, 0x00030005, 0x00000009, 0x0000006f,
    0x00030005, 0x0000000b, 0x00000061, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00040047, 0x0000000b,
    0x0000001e, 0x00000002, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006,
    0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007,
    0x0004003b, 0x00000008, 0x00000009, 0x00000003, 0x00040020, 0x0000000a, 0x00000001, 0x00000007, 0x0004003b,
    0x0000000a, 0x0000000b, 0x00000001, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0004003d, 0x00000007, 0x0000000c, 0x0000000b, 0x0003003e, 0x00000009, 0x0000000c, 0x000100fd,
    0x00010038,
};
static const uint32_t GS_IN5[] = {
    0x07230203, 0x00010600, 0x0008000b, 0x00000014, 0x00000000, 0x00020011, 0x00000002, 0x0006000b, 0x00000001,
    0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000003,
    0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000e, 0x00030010, 0x00000004, 0x00000016, 0x00040010,
    0x00000004, 0x00000000, 0x00000001, 0x00030010, 0x00000004, 0x0000001b, 0x00040010, 0x00000004, 0x0000001a,
    0x00000001, 0x00030003, 0x00000002, 0x000001cc, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000, 0x00030005,
    0x00000009, 0x00000062, 0x00030005, 0x0000000e, 0x00000061, 0x00040047, 0x00000009, 0x0000001e, 0x00000005,
    0x00040047, 0x0000000e, 0x0000001e, 0x00000005, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002,
    0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020, 0x00000008,
    0x00000003, 0x00000007, 0x0004003b, 0x00000008, 0x00000009, 0x00000003, 0x00040015, 0x0000000a, 0x00000020,
    0x00000000, 0x0004002b, 0x0000000a, 0x0000000b, 0x00000003, 0x0004001c, 0x0000000c, 0x00000007, 0x0000000b,
    0x00040020, 0x0000000d, 0x00000001, 0x0000000c, 0x0004003b, 0x0000000d, 0x0000000e, 0x00000001, 0x00040015,
    0x0000000f, 0x00000020, 0x00000001, 0x0004002b, 0x0000000f, 0x00000010, 0x00000001, 0x00040020, 0x00000011,
    0x00000001, 0x00000007, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x00050041, 0x00000011, 0x00000012, 0x0000000e, 0x00000010, 0x0004003d, 0x00000007, 0x00000013, 0x00000012,
    0x0003003e, 0x00000009, 0x00000013, 0x000100da, 0x000100fd, 0x00010038,
};

enum { OP_CONSTANT = 43, OP_CONSTANT_COMPOSITE = 44, OP_VARIABLE = 59, SC_PRIVATE = 6 };

// The instruction defining id in a module (word offset), 0 when none.
static size_t def_of(const uint32_t *w, size_t n, uint32_t id) {
    for (size_t k = 5; k < n; k += w[k] >> 16) {
        uint32_t op = w[k] & 0xffff, len = w[k] >> 16;
        if (!len) return 0;
        if ((op == OP_CONSTANT || op == OP_CONSTANT_COMPOSITE || op == OP_VARIABLE) && len >= 3 && w[k + 2] == id) return k;
    }
    return 0;
}

// 1 when constant id is (0, 0, 0, 1) as 32-bit words: a vec4, or (elems > 0) an array of elems such vec4s.
static int is_0001(const uint32_t *w, size_t n, uint32_t id, uint32_t elems) {
    size_t k = def_of(w, n, id);
    if (!k || (w[k] & 0xffff) != OP_CONSTANT_COMPOSITE) return 0;
    uint32_t parts = (w[k] >> 16) - 3;
    if (elems) {
        int ok = parts == elems;
        for (uint32_t e = 0; ok && e < parts; e++) ok = is_0001(w, n, w[k + 3 + e], 0);
        return ok;
    }
    if (parts != 4) return 0;
    static const uint32_t WANT[4] = {0, 0, 0, 0x3f800000u};
    for (uint32_t c = 0; c < 4; c++) {
        size_t m = def_of(w, n, w[k + 3 + c]);
        if (!m || (w[m] & 0xffff) != OP_CONSTANT || w[m + 3] != WANT[c]) return 0;
    }
    return 1;
}

// The demoted variable (the old id of the input) in the variant: its word count and initializer (0 none).
static int demoted(const uint32_t *w, size_t n, uint32_t var, uint32_t *init) {
    size_t k = def_of(w, n, var);
    if (!k || (w[k] & 0xffff) != OP_VARIABLE || w[k + 3] != SC_PRIVATE) return 0;
    *init = (w[k] >> 16) == 5 ? w[k + 4] : 0;
    return (int)(w[k] >> 16);
}

static void t_vk_spirv(Cpu *c) {
    (void)c;
    char why[160] = "";
    size_t n = 0;
    uint32_t init = 0;
    // the fragment program's input at location 2 (variable 11), no stage writes it: (0, 0, 0, 1)
    VkSpirvChange fs = {.demote_in = 1u << 2, .init_in = 1};
    uint32_t *v = vk_spirv_change(FS_IN2, sizeof FS_IN2 / 4, &fs, &n, why, sizeof why);
    CHECK(v != NULL);
    if (v) {
        CHECK_EQ(demoted(v, n, 11, &init), 5);
        CHECK(is_0001(v, n, init, 0));
        CHECK(v[3] > FS_IN2[3]);   // the bound grew by the new constants
    }
    free(v);
    // the old behaviour (--vk-unwritten-inputs 0): demoted, no initializer
    fs.init_in = 0;
    v = vk_spirv_change(FS_IN2, sizeof FS_IN2 / 4, &fs, &n, why, sizeof why);
    CHECK(v != NULL);
    if (v) CHECK_EQ(demoted(v, n, 11, &init), 4);
    free(v);
    // a geometry program's input array (variable 14, vec4[3]): every vertex's copy starts at (0, 0, 0, 1); its output
    // at the same location (variable 9), demoted as unread, keeps no initializer
    VkSpirvChange gs = {.demote_in = 1u << 5, .demote_out = 1u << 5, .init_in = 1};
    v = vk_spirv_change(GS_IN5, sizeof GS_IN5 / 4, &gs, &n, why, sizeof why);
    CHECK(v != NULL);
    if (v) {
        CHECK_EQ(demoted(v, n, 14, &init), 5);
        CHECK(is_0001(v, n, init, 3));
        CHECK_EQ(demoted(v, n, 9, &init), 4);
    }
    free(v);
}

// What an indirect draw needs from the device (vk_exec_indirect.c), on made-up capabilities.
static void t_vk_indirect(Cpu *c) {
    (void)c;
    VkCaps all = {.index_u8 = 1, .multi_draw_indirect = 1, .indirect_first_instance = 1, .draw_indirect_count = 1};
    all.limits.maxDrawIndirectCount = 0xffffffffu;
    VkCaps few = {0};
    few.limits.maxDrawIndirectCount = 1;
    VkIndPlan p;
    // DrawElementsIndirect (the grass): one VkDrawIndexedIndirectCommand of 20 bytes
    Draw d = {.mode = NVN_DRAW_PRIMITIVE_PATCHES, .indexed = 1, .type = NVN_INDEX_TYPE_UNSIGNED_SHORT, .ind = 0x1000,
              .max = 1};
    vk_indirect_plan(&d, &all, &p);
    CHECK(!p.refused);
    CHECK_EQ(p.form, VK_IND_ONE);
    CHECK_EQ(p.one, 20);
    CHECK_EQ(p.stride, 20);
    CHECK_EQ(p.bytes, 20);
    CHECK_EQ(p.records, 1);
    // MultiDrawArraysIndirectCount, 8 records 32 bytes apart: 7 strides and one 16-byte record
    Draw m = {.mode = NVN_DRAW_PRIMITIVE_TRIANGLES, .ind = 0x2000, .count_addr = 0x3000, .max = 8, .stride = 32};
    vk_indirect_plan(&m, &all, &p);
    CHECK(!p.refused);
    CHECK_EQ(p.form, VK_IND_COUNT);
    CHECK_EQ(p.one, 16);
    CHECK_EQ(p.bytes, 7 * 32 + 16);
    vk_indirect_plan(&m, &few, &p);   // no drawIndirectCount: refused, not guessed
    CHECK(p.refused != NULL);
    m.count_addr = 0;   // no count, no multiDrawIndirect: one command per record
    vk_indirect_plan(&m, &few, &p);
    CHECK(!p.refused);
    CHECK_EQ(p.form, VK_IND_LOOP);
    CHECK_EQ(p.records, 8);
    vk_indirect_plan(&m, &all, &p);
    CHECK_EQ(p.form, VK_IND_ONE);
    m.stride = 18;   // not a multiple of 4
    vk_indirect_plan(&m, &all, &p);
    CHECK(p.refused != NULL);
    m.stride = 8;   // shorter than a record
    vk_indirect_plan(&m, &all, &p);
    CHECK(p.refused != NULL);
    m.stride = 0, m.max = 0;   // nothing to draw
    vk_indirect_plan(&m, &all, &p);
    CHECK(!p.refused);
    CHECK_EQ(p.records, 0);
    CHECK_EQ(p.form, 0);
    d.mode = NVN_DRAW_PRIMITIVE_QUADS;   // quads' indices are rebuilt on the CPU
    vk_indirect_plan(&d, &all, &p);
    CHECK(p.refused != NULL);
    d.mode = NVN_DRAW_PRIMITIVE_TRIANGLES, d.type = NVN_INDEX_TYPE_UNSIGNED_BYTE;
    vk_indirect_plan(&d, &all, &p);
    CHECK(!p.refused);
    vk_indirect_plan(&d, &few, &p);   // 8-bit indices without index-uint8
    CHECK(p.refused != NULL);
}

const SelfTest st_vk_parts[] = {
    {"gfx-vk-spirv", NULL, t_vk_spirv},
    {"gfx-vk-indirect", NULL, t_vk_indirect},
    {NULL, NULL, NULL},
};
