// Self-tests of the Vulkan back end's parts that need no GPU: what they compute, checked on made-up inputs.
//   gfx-vk-spirv      pipeline variants of a module (vk_spirv.c): a demoted input starts at (0, 0, 0, 1); the position
//                     moved by a pushed correction (vk_spirv_position.c), refused where a viewport index is written
//   gfx-vk-indirect   what an indirect draw needs from the device (vk_exec_indirect.c)
//   gfx-vk-viewport   a viewport past the device's limits: the target's extent and the clip-space correction
//   gfx-vk-pipe-keys  the pipeline key list's file format (vk_pipe_keys.c)
//   gfx-vk-pipe-states  the shipped pipeline list's text (vk_pipe_states.c)
//   gfx-vk-caps       the capability table's answers on made-up devices: shader needs, a compute workgroup, the
//                     vertex bindings of a 16-binding device, the sampler and depth bounds a device allows
//   gfx-vk-retire     objects let go during a job (vk_retire.c): kept until that job completed, never waited for
//   gfx-vk-op-order   which commands record work after a full barrier (vk_exec.c)
// doc: docs/dev/reference/vk-pipelines.md#how-to-test-it
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvn/nvn.h"
#include "nvn/nvn_ids.h"
#include "selftest.h"
#include "vk/vk_exec.h"
#include "vk/vk_int.h"
#include "vk/vk_motion.h"
#include "vk/vk_retire.h"
#include "vk/vk_tex_index.h"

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

// Three more, for the position's correction (glslangValidator -V -g0 --target-env vulkan1.3, Vulkan SDK 1.4.363):
//   vertex:   layout(location = 0) in vec4 a; void main() { gl_Position = a; }
//   geometry: layout(points) in; layout(points, max_vertices = 1) out;
//             void main() { gl_Position = gl_in[0].gl_Position; EmitVertex(); }
//   the same geometry program writing gl_ViewportIndex = 1 before EmitVertex()
static const uint32_t VS_POS[] = {
    0x07230203, 0x00010600, 0x0008000b, 0x00000015, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001,
    0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000000,
    0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x00000011, 0x00030047, 0x0000000b, 0x00000002, 0x00050048,
    0x0000000b, 0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000000b, 0x00000001, 0x0000000b, 0x00000001,
    0x00050048, 0x0000000b, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000000b, 0x00000003, 0x0000000b,
    0x00000004, 0x00040047, 0x00000011, 0x0000001e, 0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003,
    0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040015,
    0x00000008, 0x00000020, 0x00000000, 0x0004002b, 0x00000008, 0x00000009, 0x00000001, 0x0004001c, 0x0000000a,
    0x00000006, 0x00000009, 0x0006001e, 0x0000000b, 0x00000007, 0x00000006, 0x0000000a, 0x0000000a, 0x00040020,
    0x0000000c, 0x00000003, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000003, 0x00040015, 0x0000000e,
    0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f, 0x00000000, 0x00040020, 0x00000010, 0x00000001,
    0x00000007, 0x0004003b, 0x00000010, 0x00000011, 0x00000001, 0x00040020, 0x00000013, 0x00000003, 0x00000007,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x00000007,
    0x00000012, 0x00000011, 0x00050041, 0x00000013, 0x00000014, 0x0000000d, 0x0000000f, 0x0003003e, 0x00000014,
    0x00000012, 0x000100fd, 0x00010038,
};
static const uint32_t GS_POS[] = {
    0x07230203, 0x00010600, 0x0008000b, 0x00000019, 0x00000000, 0x00020011, 0x00000002, 0x0006000b, 0x00000001,
    0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000003,
    0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x00000013, 0x00030010, 0x00000004, 0x00000013, 0x00040010,
    0x00000004, 0x00000000, 0x00000001, 0x00030010, 0x00000004, 0x0000001b, 0x00040010, 0x00000004, 0x0000001a,
    0x00000001, 0x00030047, 0x0000000b, 0x00000002, 0x00050048, 0x0000000b, 0x00000000, 0x0000000b, 0x00000000,
    0x00050048, 0x0000000b, 0x00000001, 0x0000000b, 0x00000001, 0x00050048, 0x0000000b, 0x00000002, 0x0000000b,
    0x00000003, 0x00050048, 0x0000000b, 0x00000003, 0x0000000b, 0x00000004, 0x00030047, 0x00000010, 0x00000002,
    0x00050048, 0x00000010, 0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x00000010, 0x00000001, 0x0000000b,
    0x00000001, 0x00050048, 0x00000010, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x00000010, 0x00000003,
    0x0000000b, 0x00000004, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006,
    0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040015, 0x00000008, 0x00000020, 0x00000000,
    0x0004002b, 0x00000008, 0x00000009, 0x00000001, 0x0004001c, 0x0000000a, 0x00000006, 0x00000009, 0x0006001e,
    0x0000000b, 0x00000007, 0x00000006, 0x0000000a, 0x0000000a, 0x00040020, 0x0000000c, 0x00000003, 0x0000000b,
    0x0004003b, 0x0000000c, 0x0000000d, 0x00000003, 0x00040015, 0x0000000e, 0x00000020, 0x00000001, 0x0004002b,
    0x0000000e, 0x0000000f, 0x00000000, 0x0006001e, 0x00000010, 0x00000007, 0x00000006, 0x0000000a, 0x0000000a,
    0x0004001c, 0x00000011, 0x00000010, 0x00000009, 0x00040020, 0x00000012, 0x00000001, 0x00000011, 0x0004003b,
    0x00000012, 0x00000013, 0x00000001, 0x00040020, 0x00000014, 0x00000001, 0x00000007, 0x00040020, 0x00000017,
    0x00000003, 0x00000007, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x00060041, 0x00000014, 0x00000015, 0x00000013, 0x0000000f, 0x0000000f, 0x0004003d, 0x00000007, 0x00000016,
    0x00000015, 0x00050041, 0x00000017, 0x00000018, 0x0000000d, 0x0000000f, 0x0003003e, 0x00000018, 0x00000016,
    0x000100da, 0x000100fd, 0x00010038,
};
static const uint32_t GS_VPI[] = {
    0x07230203, 0x00010600, 0x0008000b, 0x0000001c, 0x00000000, 0x00020011, 0x00000002, 0x00020011, 0x00000039,
    0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000003, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x00000013, 0x0000001a, 0x00030010,
    0x00000004, 0x00000013, 0x00040010, 0x00000004, 0x00000000, 0x00000001, 0x00030010, 0x00000004, 0x0000001b,
    0x00040010, 0x00000004, 0x0000001a, 0x00000001, 0x00030047, 0x0000000b, 0x00000002, 0x00050048, 0x0000000b,
    0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000000b, 0x00000001, 0x0000000b, 0x00000001, 0x00050048,
    0x0000000b, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000000b, 0x00000003, 0x0000000b, 0x00000004,
    0x00030047, 0x00000010, 0x00000002, 0x00050048, 0x00000010, 0x00000000, 0x0000000b, 0x00000000, 0x00050048,
    0x00000010, 0x00000001, 0x0000000b, 0x00000001, 0x00050048, 0x00000010, 0x00000002, 0x0000000b, 0x00000003,
    0x00050048, 0x00000010, 0x00000003, 0x0000000b, 0x00000004, 0x00040047, 0x0000001a, 0x0000000b, 0x0000000a,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017,
    0x00000007, 0x00000006, 0x00000004, 0x00040015, 0x00000008, 0x00000020, 0x00000000, 0x0004002b, 0x00000008,
    0x00000009, 0x00000001, 0x0004001c, 0x0000000a, 0x00000006, 0x00000009, 0x0006001e, 0x0000000b, 0x00000007,
    0x00000006, 0x0000000a, 0x0000000a, 0x00040020, 0x0000000c, 0x00000003, 0x0000000b, 0x0004003b, 0x0000000c,
    0x0000000d, 0x00000003, 0x00040015, 0x0000000e, 0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f,
    0x00000000, 0x0006001e, 0x00000010, 0x00000007, 0x00000006, 0x0000000a, 0x0000000a, 0x0004001c, 0x00000011,
    0x00000010, 0x00000009, 0x00040020, 0x00000012, 0x00000001, 0x00000011, 0x0004003b, 0x00000012, 0x00000013,
    0x00000001, 0x00040020, 0x00000014, 0x00000001, 0x00000007, 0x00040020, 0x00000017, 0x00000003, 0x00000007,
    0x00040020, 0x00000019, 0x00000003, 0x0000000e, 0x0004003b, 0x00000019, 0x0000001a, 0x00000003, 0x0004002b,
    0x0000000e, 0x0000001b, 0x00000001, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x00060041, 0x00000014, 0x00000015, 0x00000013, 0x0000000f, 0x0000000f, 0x0004003d, 0x00000007,
    0x00000016, 0x00000015, 0x00050041, 0x00000017, 0x00000018, 0x0000000d, 0x0000000f, 0x0003003e, 0x00000018,
    0x00000016, 0x0003003e, 0x0000001a, 0x0000001b, 0x000100da, 0x000100fd, 0x00010038,
};

enum { OP_CONSTANT = 43, OP_CONSTANT_COMPOSITE = 44, OP_VARIABLE = 59, SC_PRIVATE = 6 };
enum { OP_ENTRY_POINT = 15, OP_TYPE_STRUCT = 30, OP_TYPE_POINTER = 32, OP_STORE = 62, OP_VECTOR_SHUFFLE = 79, OP_INSERT = 82,
       OP_FADD = 129, OP_FMUL = 133, OP_DECORATE = 71, OP_MEMBER_DECORATE = 72, OP_EMIT_VERTEX = 218, OP_RETURN = 253,
       SC_PUSH_CONSTANT = 9, DEC_BLOCK = 2, DEC_OFFSET = 35 };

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

// The instructions with opcode op in a module.
static int op_count(const uint32_t *w, size_t n, uint32_t op) {
    int c = 0;
    for (size_t k = 5; k < n && w[k] >> 16; k += w[k] >> 16) c += (w[k] & 0xffff) == op;
    return c;
}

// The one PushConstant variable of a module (its id), 0 when there is none or more than one: its type a Block whose
// member 0 is at offset 0, and listed in the entry point's interface (SPIR-V 1.4 and later list every global).
static uint32_t pushed(const uint32_t *w, size_t n) {
    uint32_t var = 0, ptr = 0, blk = 0, listed = 0, block = 0, offset0 = 0;
    for (size_t k = 5; k < n && w[k] >> 16; k += w[k] >> 16)
        if ((w[k] & 0xffff) == OP_VARIABLE && w[k + 3] == SC_PUSH_CONSTANT) {
            if (var) return 0;
            var = w[k + 2], ptr = w[k + 1];
        }
    for (size_t k = 5; k < n && w[k] >> 16; k += w[k] >> 16) {
        uint32_t op = w[k] & 0xffff, len = w[k] >> 16;
        if (op == OP_TYPE_POINTER && w[k + 1] == ptr) blk = w[k + 3];
        if (op == OP_ENTRY_POINT)
            for (uint32_t a = 3; a < len; a++) listed |= w[k + a] == var;   // the name's words never equal a small id
    }
    for (size_t k = 5; k < n && w[k] >> 16; k += w[k] >> 16) {
        uint32_t op = w[k] & 0xffff;
        block |= op == OP_DECORATE && w[k + 1] == blk && w[k + 2] == DEC_BLOCK;
        offset0 |= op == OP_MEMBER_DECORATE && w[k + 1] == blk && w[k + 2] == 0 && w[k + 3] == DEC_OFFSET && w[k + 4] == 0;
    }
    return var && listed && block && offset0 ? var : 0;
}

// Vertex exits right after a store of the moved position. Only Z may change in a depth conversion.
static int moved_before(const uint32_t *w, size_t n, uint32_t site, uint32_t result) {
    int c = 0;
    size_t prev = 0;
    for (size_t k = 5; k < n && w[k] >> 16; prev = k, k += w[k] >> 16) {
        if ((w[k] & 0xffff) != site || !prev || (w[prev] & 0xffff) != OP_STORE) continue;
        for (size_t m = 5; m < n && w[m] >> 16; m += w[m] >> 16)
            if ((w[m] & 0xffff) == result && w[m + 2] == w[prev + 2] &&
                (result != OP_INSERT || ((w[m] >> 16) == 6 && w[m + 5] == 2))) {
                c++;
                break;
            }
    }
    return c;
}

// doc: docs/dev/reference/vk-caps.md#viewport-limits
// The position's correction: one pushed vec4, applied before each return of a vertex program and before each vertex a
// geometry program emits (x' = x k.x + w k.z, y' = y k.y + w k.w: two multiplies and one add each); the other
// programs' words untouched but for what is added. A viewport index only precludes the XY change.
static void position_checks(void) {
    char why[160] = "";
    size_t n = 0;
    uint32_t *v = vk_spirv_fix_position(VS_POS, sizeof VS_POS / 4, VK_POSITION_XY, &n, why, sizeof why);
    CHECK(v != NULL);
    if (v) {
        CHECK(pushed(v, n) != 0);
        CHECK(v[3] > VS_POS[3]);
        CHECK_EQ(moved_before(v, n, OP_RETURN, OP_VECTOR_SHUFFLE), op_count(VS_POS, sizeof VS_POS / 4, OP_RETURN));
        CHECK_EQ(op_count(v, n, OP_FMUL) - op_count(VS_POS, sizeof VS_POS / 4, OP_FMUL), 2);
        CHECK_EQ(op_count(v, n, OP_FADD) - op_count(VS_POS, sizeof VS_POS / 4, OP_FADD), 1);
    }
    free(v);
    v = vk_spirv_fix_position(GS_POS, sizeof GS_POS / 4, VK_POSITION_XY, &n, why, sizeof why);
    CHECK(v != NULL);
    if (v) {
        CHECK(pushed(v, n) != 0);
        CHECK_EQ(moved_before(v, n, OP_EMIT_VERTEX, OP_VECTOR_SHUFFLE), 1);
        CHECK_EQ(moved_before(v, n, OP_RETURN, OP_VECTOR_SHUFFLE), 0);   // a geometry program's vertices leave at EmitVertex only
    }
    free(v);
    VkSpirvChange both = {.demote_out = 1u << 5, .fix_position = VK_POSITION_XY | VK_POSITION_Z};
    v = vk_spirv_change(GS_POS, sizeof GS_POS / 4, &both, &n, why, sizeof why);
    CHECK(v != NULL);
    if (v) {
        CHECK(pushed(v, n) != 0);
        CHECK_EQ(moved_before(v, n, OP_EMIT_VERTEX, OP_INSERT), 1);
        CHECK_EQ(op_count(v, n, OP_FMUL) - op_count(GS_POS, sizeof GS_POS / 4, OP_FMUL), 3);
        CHECK_EQ(op_count(v, n, OP_FADD) - op_count(GS_POS, sizeof GS_POS / 4, OP_FADD), 2);
    }
    free(v);
    v = vk_spirv_fix_position(GS_VPI, sizeof GS_VPI / 4, VK_POSITION_Z, &n, why, sizeof why);
    CHECK(v != NULL);
    if (v) {
        CHECK_EQ(pushed(v, n), 0);
        CHECK_EQ(op_count(v, n, OP_VARIABLE), op_count(GS_VPI, sizeof GS_VPI / 4, OP_VARIABLE));
        CHECK_EQ(moved_before(v, n, OP_EMIT_VERTEX, OP_INSERT), op_count(GS_VPI, sizeof GS_VPI / 4, OP_EMIT_VERTEX));
        CHECK_EQ(moved_before(v, n, OP_RETURN, OP_INSERT), 0);
    }
    free(v);
    why[0] = 0;
    v = vk_spirv_fix_position(GS_VPI, sizeof GS_VPI / 4, VK_POSITION_XY, &n, why, sizeof why);
    CHECK(v == NULL);
    CHECK(strstr(why, "viewport index") != NULL);
    free(v);
    CHECK(vk_spirv_fix_position(VS_POS, 4, VK_POSITION_XY, &n, why, sizeof why) == NULL);   // not a module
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
    position_checks();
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

// ---- gfx-vk-viewport: a viewport past the device's limits (vk_viewport.c)
static float window_of(float ndc, float origin, float extent) { return origin + (ndc + 1) * extent / 2; }

// Each clip-space point, moved by k, lands where the game's viewport g puts it in the host viewport v.
static int same_windows(const VkViewport *g, const VkViewport *v, const float k[4]) {
    static const float P[4][3] = {{-1, -1, 1}, {0.25f, -0.5f, 2}, {1, 1, 0.5f}, {-0.7f, 0.9f, 3}};   // x, y, w
    for (int i = 0; i < 4; i++) {
        float x = P[i][0] * P[i][2], y = P[i][1] * P[i][2], w = P[i][2];
        float hx = x * k[0] + w * k[2], hy = y * k[1] + w * k[3];
        float dx = window_of(hx / w, v->x, v->width) - window_of(x / w, g->x, g->width);
        float dy = window_of(hy / w, v->y, v->height) - window_of(y / w, g->y, g->height);
        if (dx * dx + dy * dy > 0.05f * 0.05f) return 0;
    }
    return 1;
}

static void t_vk_viewport(Cpu *c) {
    (void)c;
    float k[4];
    VkVpLimits l16 = {16384, 16384, -32768, 32767}, l32 = {32768, 32768, -65536, 65535};
    VkViewport in = {0, 0, 1024, 1024, 0, 1}, v = in;
    CHECK_EQ(vk_viewport_correct(&v, k, &l16, 1024, 1024), 0);   // inside the limits: as it is, k the identity
    CHECK(!memcmp(&v, &in, sizeof v));
    CHECK(k[0] == 1 && k[1] == 1 && k[2] == 0 && k[3] == 0);
    // the tutorial's sun shadow pass (15,582 x 20,353 at -5,653, -19,329 into 1024 x 1024), upper-left flipped
    VkViewport sun = {-5653, -19329 + 20353, 15582, -20353, 0, 1};
    v = sun;
    CHECK_EQ(vk_viewport_correct(&v, k, &l16, 1024, 1024), 1);
    CHECK(v.x == sun.x && v.width == sun.width);   // x is inside: kept
    CHECK(v.y == 1024 && v.height == -1024);       // y is past 16,384: the target's rows, flipped as the game's
    CHECK(same_windows(&sun, &v, k));
    v = sun;
    CHECK_EQ(vk_viewport_correct(&v, k, &l32, 1024, 1024), 0);   // a device with 32,768: nothing to do
    // a court's first frame: 54,391 x 61,604 (both axes past 32,768)
    VkViewport court = {-26683, -30301 + 61604, 54391, -61604, 0, 1};
    v = court;
    CHECK_EQ(vk_viewport_correct(&v, k, &l32, 2048, 2048), 1);
    CHECK(v.x == 0 && v.width == 2048 && v.y == 2048 && v.height == -2048);
    CHECK(same_windows(&court, &v, k));
    // the old answer: kept inside the limits, so the windows differ
    v = sun;
    CHECK_EQ(vk_viewport_clamp(&v, &l16), 1);
    CHECK(v.height == -16384 && v.y + v.height == -19329);
    float id[4] = {1, 1, 0, 0};
    CHECK(!same_windows(&sun, &v, id));

    const float bounds[] = {l32.lo, l32.hi}, neg[] = {-0.25f, -0.390625f}, pos[] = {0.375f, 0.25f};
    v = (VkViewport){-65536, -32768, 32768, -32768, 0, 1};
    vk_viewport_jitter(&v, neg, bounds);
    CHECK(vk_viewport_fits(&v, &l32) && v.x == -65536 && v.y == -32768 && v.height == -32768);
    v = (VkViewport){32767, 32767, 32768, 32768, 0, 1};
    vk_viewport_jitter(&v, pos, bounds);
    CHECK(vk_viewport_fits(&v, &l32) && v.x == 32767 && v.y == 32767 && v.width == 32768);
    v = (VkViewport){0, 1440, 2560, -1440, 0, 1};
    vk_viewport_jitter(&v, neg, bounds);
    CHECK(v.x == neg[0] && v.y == 1440 + neg[1] && v.width == 2560 && v.height == -1440);
}

// The pipeline key list's format (vk_pipe_keys.c): records made from a key and its shaders name the shaders by key
// and keep no run's ids; a file of them reads back whole; a cut file, bytes past its count, a changed byte, a repeated
// record and records with fields out of range keep the valid records and ask for the file to be written again; another
// magic, version or record size keeps none. doc: docs/dev/reference/vk-pipelines.md#the-key-list
static VkGfxKey key_of(int n) {
    VkGfxKey k;
    memset(&k, 0, sizeof k);
    k.shader[0] = 1000 + (uint64_t)n, k.shader[1] = 2000;   // per-run ids: never in a record
    k.color_fmt[0] = VK_FORMAT_R8G8B8A8_UNORM, k.depth_fmt = VK_FORMAT_D32_SFLOAT;
    k.topology_class = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, k.samples = 1, k.patch_points = 3, k.point_size = 1;
    k.vattr[0] = (uint32_t)n, k.channel_mask = 0xf, k.sample_mask = 1;
    return k;
}

static void rehash(VkKeyRec *x) {   // FNV-1a of the bytes before the hash, as a writer of the file makes it
    const uint8_t *p = (const uint8_t *)x;
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < offsetof(VkKeyRec, hash); i++) h = (h ^ p[i]) * 0x100000001b3ull;
    x->hash = h ? h : 1;
}

static size_t parsed(const uint8_t *b, size_t size, int *whole, uint64_t *bad) {
    VkKeyRec *r = NULL;
    size_t n = 0;
    char why[200];
    *whole = vk_keys_parse(b, size, &r, &n, bad, why, sizeof why);
    free(r);
    return n;
}

// Only the original vertex input, rasterisation and depth state affect the previous-position pass.
// doc: docs/dev/reference/vk-pipelines.md#motion-pipelines
static void motion_keys(void) {
    VkGfxKey a = key_of(1), b = a;
    a.shader[0] = 9, a.shader[1] = 12;
    b.shader[0] = 16, b.shader[1] = 24;
    b.blend_enable ^= 1;
    b.blend[0][1] ^= 1;
    b.channel_mask ^= 4;
    b.color_fmt[2] = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    b.fxaa_off = b.a2c = 1;
    VkGfxKey x = vk_motion_key(&a, 42), y = vk_motion_key(&b, 42);
    CHECK(!memcmp(&x, &y, sizeof x));
    CHECK(x.color_fmt[0] == VK_FORMAT_R32G32_UINT && x.color_fmt[2] == 0);
    CHECK(x.shader[0] == 42 && x.shader[1] == 0 && x.channel_mask == 3);
    CHECK(!x.fxaa_off && !x.a2c && !x.blend_enable && x.logic_op == 3);
    y = vk_motion_key(&b, 43);
    CHECK(memcmp(&x, &y, sizeof x));
    b.vattr[2] ^= 1;
    y = vk_motion_key(&b, 42);
    CHECK(memcmp(&x, &y, sizeof x));
    b = a;
    b.depth_minus_one ^= 1;
    y = vk_motion_key(&b, 42);
    CHECK(memcmp(&x, &y, sizeof x));
    b = a;
    b.depth_fmt ^= 1;
    y = vk_motion_key(&b, 42);
    CHECK(memcmp(&x, &y, sizeof x));
    VkGfxKey k = {0};
    CHECK(!vk_motion_candidate(&k));
    k.color_fmt[2] = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    k.vinstance = 1;
    k.blend_enable = 1;
    CHECK(vk_motion_candidate(&k));
    k.color_fmt[0] = k.color_fmt[2];
    k.color_fmt[2] = 0;
    CHECK(!vk_motion_candidate(&k));
    k.blend_enable = 2;
    CHECK(vk_motion_candidate(&k));
    k.blend_enable = 1;
    k.vinstance = 0;
    CHECK(vk_motion_candidate(&k));
    k.color_fmt[0] = VK_FORMAT_R8G8B8A8_SRGB;
    CHECK(!vk_motion_candidate(&k));
}

// A default stream at 16 and a gap in the active bindings. Each part of the binding can change alone.
static void motion_streams(void) {
    VkRecordedVertices now = {0}, saved = {0};
    const unsigned mask = (1u << 16) | 5u;
    saved.buffer[0] = saved.buffer[2] = saved.buffer[16] = (VkBuffer)(uintptr_t)1;
    saved.buffer[1] = (VkBuffer)(uintptr_t)2;
    saved.size[0] = saved.size[2] = 256;
    saved.size[16] = 16;
    CHECK_EQ(vk_exec_restore_slots(&now, &saved, mask), mask);
    CHECK_EQ(vk_exec_restore_slots(&now, &saved, mask), 0);
    CHECK(now.buffer[1] == VK_NULL_HANDLE);
    saved.offset[2] = 32;
    CHECK_EQ(vk_exec_restore_slots(&now, &saved, mask), 4);
    saved.size[2] = 192;
    CHECK_EQ(vk_exec_restore_slots(&now, &saved, mask), 4);
    saved.stride[2] = 16;
    CHECK_EQ(vk_exec_restore_slots(&now, &saved, mask), 4);
    saved.buffer[2] = saved.buffer[1];
    CHECK_EQ(vk_exec_restore_slots(&now, &saved, 1), 0);
    CHECK_EQ(vk_exec_restore_slots(&now, &saved, mask), 4);
    memset(now.buffer, 0, sizeof now.buffer);
    CHECK_EQ(vk_exec_restore_slots(&now, &saved, mask), mask);
    CHECK_EQ(now.requests, 22);
}

static void t_vk_pipe_keys(Cpu *c) {
    (void)c;
    motion_keys();
    motion_streams();
    VkShader vs = {0}, fs = {0};
    for (int i = 0; i < 32; i++) snprintf(vs.key + 2 * i, 3, "%02x", i), snprintf(fs.key + 2 * i, 3, "%02x", 255 - i);
    VkShader *st[6] = {&vs, &fs, NULL, NULL, NULL, NULL};
    VkKeyRec r[4];
    for (int i = 0; i < 3; i++) {
        VkGfxKey k = key_of(i);
        vk_keys_rec_make(&r[i], &k, st);
    }
    char why[160];
    CHECK(vk_keys_rec_check(&r[0], why, sizeof why));
    CHECK(r[0].key[0][0] == 0 && r[0].key[0][31] == 31 && r[0].key[1][0] == 255 && r[0].key[2][0] == 0);
    CHECK(r[0].state.shader[0] == 0 && r[0].state.shader[1] == 0);   // the ids are not kept
    CHECK(r[0].state.vattr[0] == 0 && r[1].state.vattr[0] == 1 && r[0].hash != r[1].hash);
    // doc: docs/dev/reference/vk-pipelines.md#made-ahead
    VkKeyRec legacy = r[1];
    legacy.state.patch_points = 4;
    vk_keys_rec_seal(&legacy);
    CHECK(legacy.hash != r[1].hash);
    CHECK(vk_keys_normalize(&legacy));
    CHECK(!memcmp(&legacy, &r[1], sizeof legacy));
    CHECK(!vk_keys_normalize(&legacy));
    legacy.state.topology_class = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    legacy.state.patch_points = 4;
    CHECK(!vk_keys_normalize(&legacy) && legacy.state.patch_points == 4);
    legacy = (VkKeyRec){0};
    legacy.key[5][0] = 1;
    CHECK(!vk_keys_normalize(&legacy) && legacy.state.patch_points == 0);
    VkGfxKey sample = {.topology_class = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, .color_fmt = {37}};
    VkShader vertex = {.outputs_generic = 1}, fragment = {.game_composite = 1};
    CHECK(vk_fxaa_candidate(&sample, &vertex, &fragment));
    sample.depth_fmt = VK_FORMAT_D24_UNORM_S8_UINT;
    CHECK(!vk_fxaa_candidate(&sample, &vertex, &fragment));
    sample.depth_fmt = 0, sample.shader[2] = 1;
    CHECK(!vk_fxaa_candidate(&sample, &vertex, &fragment));
    sample.shader[2] = 0, vertex.outputs_generic = 0;
    CHECK(!vk_fxaa_candidate(&sample, &vertex, &fragment));
    CHECK(!vk_fxaa_candidate(&sample, NULL, &fragment));
    size_t size = 0;
    uint8_t *b = vk_keys_bytes(r, 3, &size);
    CHECK(b && size == 24 + 3 * sizeof(VkKeyRec));
    if (!b) return;
    int whole;
    uint64_t bad;
    VkKeyRec *back = NULL;
    size_t n = 0;
    CHECK(vk_keys_parse(b, size, &back, &n, &bad, why, sizeof why) == 1);
    CHECK(n == 3 && bad == 0 && back && !memcmp(back, r, sizeof(VkKeyRec) * 3));
    free(back);
    CHECK_EQ(parsed(b, size - 10, &whole, &bad), 2);   // cut: the two whole records
    CHECK(!whole);
    uint8_t *more = malloc(size + 5);
    memcpy(more, b, size), memset(more + size, 0, 5);
    CHECK_EQ(parsed(more, size + 5, &whole, &bad), 3);   // bytes past its count
    CHECK(!whole);
    memcpy(more, b, size);
    more[24 + sizeof(VkKeyRec) + 200] ^= 1;   // a byte of the second record's state
    CHECK_EQ(parsed(more, size, &whole, &bad), 2);
    CHECK(!whole && bad == 1);
    memcpy(more, b, size);
    memcpy(more + 24 + 2 * sizeof(VkKeyRec), &r[0], sizeof r[0]);   // the third repeats the first
    CHECK_EQ(parsed(more, size, &whole, &bad), 2);
    CHECK(!whole && bad == 0);
    static const struct { size_t at; uint32_t value; } WRONG[] = {{0, 'X'}, {8, 3}, {12, 391}};   // magic, version, size
    for (size_t w = 0; w < sizeof WRONG / sizeof *WRONG; w++) {
        memcpy(more, b, size);
        memcpy(more + WRONG[w].at, &WRONG[w].value, 4);
        CHECK_EQ(parsed(more, size, &whole, &bad), 0);
        CHECK(!whole);
    }
    CHECK_EQ(parsed(b, 10, &whole, &bad), 0);
    CHECK(!whole);
    free(more), free(b);
    b = vk_keys_bytes(r, 0, &size);   // an empty list is a whole file
    CHECK_EQ(parsed(b, size, &whole, &bad), 0);
    CHECK(whole);
    free(b);
    // fields out of range: each record refused on its own (the hash made again, as a foreign writer would)
    for (int f = 0; f < 7; f++) {
        VkKeyRec x = r[0];
        if (f == 0) x.state.samples = 3;
        if (f == 1) x.state.shader[2] = 7;
        if (f == 2) x.state.color_fmt[1] = 5000;
        if (f == 3) x.state.point_size = NAN;
        if (f == 4) memset(x.key[0], 0, 32);
        if (f == 5) x.state.topology_class = 2;
        if (f == 6) x.state.pad = 1;
        rehash(&x);
        CHECK(!vk_keys_rec_check(&x, why, sizeof why));
    }
    VkKeyRec ok = r[0];
    rehash(&ok);
    CHECK(vk_keys_rec_check(&ok, why, sizeof why));   // the hash made here is the file's

    // a compute pipeline: only its compute shader's key (the sixth) and a zero state; listed with the graphics ones
    VkShader cs = {0};
    for (int i = 0; i < 32; i++) snprintf(cs.key + 2 * i, 3, "%02x", 100 + i);
    VkKeyRec comp;
    vk_keys_rec_make_compute(&comp, &cs);
    CHECK(vk_keys_rec_check(&comp, why, sizeof why));
    CHECK(comp.key[5][0] == 100 && comp.key[5][31] == 131 && comp.key[0][0] == 0 && comp.state.samples == 0);
    for (int f = 0; f < 3; f++) {   // each way a compute record can be wrong
        VkKeyRec x = comp;
        if (f == 0) x.key[0][0] = 1;       // and a vertex stage
        if (f == 1) x.state.samples = 1;   // and a state
        if (f == 2) memset(x.key[5], 0, 32), x.key[1][3] = 9;   // no compute key and no vertex one
        rehash(&x);
        CHECK(!vk_keys_rec_check(&x, why, sizeof why));
    }
    VkKeyRec mixed[3] = {r[0], comp, r[1]};
    b = vk_keys_bytes(mixed, 3, &size);
    CHECK(b && vk_keys_parse(b, size, &back, &n, &bad, why, sizeof why) == 1);
    CHECK(n == 3 && back && !memcmp(back, mixed, sizeof mixed));
    free(back), free(b);

    // a version 1 list (before compute pipelines were listed: five keys, 392 bytes a record, the hash over 384) is read
    // whole and asks to be written again; a changed byte refuses that record only
    enum { LEGACY = 392 };
    uint8_t v1[24 + 2 * LEGACY];
    memset(v1, 0, sizeof v1);
    memcpy(v1, "MTFPKEYS", 8);
    uint32_t head[4] = {1, LEGACY, 2, 0};
    memcpy(v1 + 8, head, sizeof head);
    for (int i = 0; i < 2; i++) {
        uint8_t *p = v1 + 24 + i * LEGACY;
        memcpy(p, r[i].key, 160), memcpy(p + 160, &r[i].state, sizeof r[i].state);
        uint64_t h = 0xcbf29ce484222325ull;
        for (size_t k = 0; k < LEGACY - 8; k++) h = (h ^ p[k]) * 0x100000001b3ull;
        memcpy(p + LEGACY - 8, &h, 8);
    }
    CHECK(vk_keys_parse(v1, sizeof v1, &back, &n, &bad, why, sizeof why) == 0);   // read, but to be written again
    CHECK(n == 2 && bad == 0 && back && !memcmp(&back[0], &r[0], sizeof r[0]) && !memcmp(&back[1], &r[1], sizeof r[1]));
    free(back);
    v1[24 + LEGACY + 200] ^= 1;
    CHECK_EQ(parsed(v1, sizeof v1, &whole, &bad), 1);
    CHECK(!whole && bad == 1);
}

// The shipped pipeline list's text (vk_pipe_states.c): the fixture tests/test_pipe_states.py writes and reads (the same
// text, the same three record hashes), each field where VkGfxKey has it and the defaults of the fields a line leaves out,
// every line written back as it was, the depth formats a device without D24 uses, spaces before and between fields, and
// every way a line or the header can be wrong: the line refused alone, the others kept. doc: docs/dev/reference/vk-pipelines.md#the-shipped-list
static const char STATES_GOLDEN[] =
    "# made-up records: a compute pipeline, a graphics one with most fields, one with a geometry stage\n"
    "mtf-pipeline-states 1\n"
    "cs=1111111111111111111111111111111111111111111111111111111111111111\n"
    "vs=a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1 "
    "fs=b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2 va0=a40000 va3=1 inst=4 ct0=37 ct1=43 "
    "depth=129 stencil=129 blend=1 cmask=fffffff0 bl0=010203040506 patch=4 vpfix=1 psize=40000000\n"
    "vs=c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3 "
    "gs=d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4 smask=f depth=125 topo=0 samples=4\n";
static const uint64_t STATES_HASHES[3] = {0x8cd8c7b98afe27c5ull, 0x61ce9ec5029165cbull, 0x7a7a8d69231b2cfbull};

static size_t states_of(const char *text, int *whole, uint64_t *bad) {
    VkKeyRec *r = NULL;
    size_t n = 0;
    char why[300];
    *whole = vk_states_parse(text, &r, &n, bad, why, sizeof why);
    free(r);
    return n;
}

static void t_vk_pipe_states(Cpu *c) {
    (void)c;
    VkKeyRec *r = NULL;
    size_t n = 0;
    uint64_t bad = 0;
    char why[300], line[1200];
    CHECK_EQ(vk_states_parse(STATES_GOLDEN, &r, &n, &bad, why, sizeof why), 1);
    CHECK(n == 3 && bad == 0 && r);
    if (!r || n != 3) return free(r);
    const char *body = strchr(strchr(STATES_GOLDEN, '\n') + 1, '\n') + 1;   // the records' lines
    for (size_t i = 0; i < 3; i++) {
        CHECK_EQ(r[i].hash, STATES_HASHES[i]);
        CHECK(vk_keys_rec_check(&r[i], why, sizeof why));
        size_t len = vk_states_line(&r[i], line, sizeof line);
        const char *end = strchr(body, '\n');
        CHECK(len == (size_t)(end - body) && !memcmp(line, body, len));   // written back as it was
        body = end + 1;
    }
    CHECK(r[0].key[5][0] == 0x11 && r[0].key[0][0] == 0 && r[0].state.samples == 0 && r[0].state.sample_mask == 0);
    const VkGfxKey *k = &r[1].state;
    CHECK(r[1].key[0][31] == 0xa1 && r[1].key[1][0] == 0xb2 && r[1].key[2][0] == 0);
    CHECK(k->vattr[0] == 0xa40000 && k->vattr[3] == 1 && k->vinstance == 4 && k->sample_mask == 1);
    CHECK(k->color_fmt[0] == 37 && k->color_fmt[1] == 43 && k->depth_fmt == 129 && k->stencil_fmt == 129);
    CHECK(k->blend_enable == 1 && k->channel_mask == 0xfffffff0 && k->blend[0][0] == 1 && k->blend[0][5] == 6);
    CHECK(k->topology_class == 3 && k->samples == 1 && k->polygon_mode == 2 && k->patch_points == 4);
    CHECK(k->depth_minus_one == 1 && k->logic_op == 3 && k->vp_fix == 1 && k->point_size == 2.0f && !k->shader[0]);
    k = &r[2].state;
    CHECK(r[2].key[2][0] == 0xd4 && k->sample_mask == 0xf && k->depth_fmt == 125 && k->stencil_fmt == 0);
    CHECK(k->topology_class == 0 && k->samples == 4 && k->patch_points == 3 && k->point_size == 1.0f);
    // a device without D24 depth: the substitutes vk_format_image gives its images, the hash made again
    VkCaps saved = g_vk.caps;
    g_vk.caps.d24s8 = 0, g_vk.caps.x8d24 = 0;
    VkKeyRec m[3];
    memcpy(m, r, sizeof m);
    CHECK_EQ(vk_states_for_device(&m[0]), 0);
    CHECK_EQ(vk_states_for_device(&m[1]), 1);
    CHECK_EQ(vk_states_for_device(&m[2]), 1);
    CHECK(m[1].state.depth_fmt == VK_FORMAT_D32_SFLOAT_S8_UINT);
    CHECK(m[1].state.stencil_fmt == VK_FORMAT_D32_SFLOAT_S8_UINT && m[2].state.depth_fmt == VK_FORMAT_D32_SFLOAT);
    CHECK(m[1].hash != r[1].hash && vk_keys_rec_check(&m[1], why, sizeof why));
    g_vk.caps.d24s8 = 1, g_vk.caps.x8d24 = 1;
    memcpy(m, r, sizeof m);
    CHECK(!vk_states_for_device(&m[1]) && !vk_states_for_device(&m[2]) && !memcmp(m, r, sizeof m));
    g_vk.caps = saved;
    free(r);

    // each bad line refused alone; the others kept
    static const char *BAD[] = {
        " foo=1",                // not a field
        " va0=1 va0=2",          // given twice
        " ct0=37=1",             // not a value
        " inst=04",              // a leading zero
        " samples=300",          // past a byte
        " samples=3",            // not a power of two (vk_keys_rec_check)
        " va16=1",               // no 17th attribute
        " va01=1",               // an index with a leading zero
        " psize=7fc00000",       // NaN
        " ct0=5000",             // not a format
        " cs=1111111111111111111111111111111111111111111111111111111111111111",   // cs not first
        " gs=A4",                // not a key
    };
    enum { NBAD = sizeof BAD / sizeof *BAD };
    size_t cap = sizeof STATES_GOLDEN + NBAD * 120 + 400;
    char *text = malloc(cap);
    if (!text) return;
    size_t at = (size_t)snprintf(text, cap, "%s", STATES_GOLDEN);
    static const char VS[] = "vs=c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3";
    for (int i = 0; i < NBAD; i++) at += (size_t)snprintf(text + at, cap - at, "%s%s\n", VS, BAD[i]);
    snprintf(text + at, cap - at, "cs=1111111111111111111111111111111111111111111111111111111111111111 ct0=37\n"
             "fs=b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2\n");   // a state on cs; no vs
    int whole;
    CHECK_EQ(states_of(text, &whole, &bad), 3);
    CHECK(!whole && bad == NBAD + 2);
    // a repeated record is kept once; CRLF line ends read the same; the header wrong or missing gives none
    at = (size_t)snprintf(text, cap, "%s", STATES_GOLDEN);
    snprintf(text + at, cap - at, "cs=1111111111111111111111111111111111111111111111111111111111111111\n");
    CHECK_EQ(states_of(text, &whole, &bad), 3);
    CHECK(whole && bad == 0);
    at = 0;
    for (const char *p = STATES_GOLDEN; *p && at + 2 < cap; p++) {
        if (*p == '\n') text[at++] = '\r';
        text[at++] = *p;
    }
    text[at] = 0;
    CHECK_EQ(states_of(text, &whole, &bad), 3);
    CHECK(whole);
    at = (size_t)snprintf(text, cap, "%s", STATES_GOLDEN);   // spaces before and between fields: the same records
    snprintf(text + at, cap - at, "  cs=1111111111111111111111111111111111111111111111111111111111111111 \n"
             " vs=c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3  "
             "gs=d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4d4 smask=f   depth=125 topo=0 samples=4\n");
    CHECK_EQ(states_of(text, &whole, &bad), 3);
    CHECK(whole && bad == 0);
    CHECK_EQ(states_of("mtf-pipeline-states 2\ncs=11\n", &whole, &bad), 0);
    CHECK(!whole);
    CHECK_EQ(states_of("# a comment only\n", &whole, &bad), 0);
    CHECK(!whole);
    CHECK_EQ(states_of("", &whole, &bad), 0);
    CHECK(!whole);
    free(text);
}

// What a device without a feature or with the least limits Vulkan allows makes of a program's needs, on made-up
// capabilities (vk_caps.c, vk_state.c): no GPU. What no made-up device can show (a driver's own answer) stays untested.
// doc: docs/dev/reference/vk-caps.md#how-to-test-it
static void t_vk_caps(Cpu *c) {
    (void)c;
    const uint32_t FRAG = VK_SHADER_STAGE_FRAGMENT_BIT, COMP = VK_SHADER_STAGE_COMPUTE_BIT;
    VkCaps none = {0}, rd = {.storage_read_wo_format = 1}, wr = {.storage_write_wo_format = 1};
    VkCaps both = {.storage_read_wo_format = 1, .storage_write_wo_format = 1};
    // the two storage-image features are asked apart: a device with one runs the programs that need only that one
    CHECK_EQ(vk_caps_need(&none, "shaderStorageImageReadWithoutFormat", COMP), 0);
    CHECK_EQ(vk_caps_need(&none, "shaderStorageImageWriteWithoutFormat", COMP), 0);
    CHECK_EQ(vk_caps_need(&rd, "shaderStorageImageReadWithoutFormat", COMP), 1);
    CHECK_EQ(vk_caps_need(&rd, "shaderStorageImageWriteWithoutFormat", COMP), 0);
    CHECK_EQ(vk_caps_need(&wr, "shaderStorageImageReadWithoutFormat", COMP), 0);
    CHECK_EQ(vk_caps_need(&wr, "shaderStorageImageWriteWithoutFormat", COMP), 1);
    CHECK_EQ(vk_caps_need(&both, "shaderStorageImageWriteWithoutFormat", COMP), 1);
    // a need the table does not name is -1 (left to the driver, said once by the shader loader); the table's own: not
    CHECK_EQ(vk_caps_need(&both, "shaderNoSuchFeature", FRAG), -1);
    CHECK_EQ(vk_caps_need(&both, "maxNoSuchLimit>=4", FRAG), -1);
    VkCaps lim = {0};
    lim.limits.maxPerStageDescriptorSampledImages = 16;
    CHECK_EQ(vk_caps_need(&lim, "maxPerStageDescriptorSampledImages>=16", FRAG), 1);
    CHECK_EQ(vk_caps_need(&lim, "maxPerStageDescriptorSampledImages>=30", FRAG), 0);

    // A fixed wave64 carries two independent logical warps. A variable size may drop below 32
    // even when the default is 32, and only some stages may allow a size request.
    VkCaps wave = {.subgroup_stages = FRAG | COMP | VK_SHADER_STAGE_VERTEX_BIT,
                   .subgroup_size = 64, .subgroup_min = 64, .subgroup_max = 64};
    CHECK_EQ(vk_caps_need(&wave, "warp32", COMP), 1);
    CHECK_EQ(vk_caps_warp_mode(&wave, COMP, NULL), WARP_NATIVE);
    CHECK_EQ(vk_caps_need(&wave, "warp32", VK_SHADER_STAGE_GEOMETRY_BIT), 0);
    wave.subgroup_size = 32;
    wave.subgroup_min = 8;
    CHECK_EQ(vk_caps_need(&wave, "warp32", FRAG), 0);
    wave.subgroup_ctl = 1;
    wave.subgroup_req_stages = COMP;
    wave.max_compute_subgroups = 4;
    const uint32_t small[] = {32, 4, 1}, large[] = {32, 4, 2};
    CHECK_EQ(vk_caps_warp_mode(&wave, COMP, small), WARP_PIN_32);
    CHECK_EQ(vk_caps_warp_mode(&wave, COMP, large), WARP_UNAVAILABLE);
    CHECK_EQ(vk_caps_need(&wave, "warp32", FRAG), 0);
    wave.subgroup_min = 32;
    CHECK_EQ(vk_caps_warp_mode(&wave, COMP, large), WARP_NATIVE);
    wave.subgroup_max = 32;
    CHECK_EQ(vk_caps_warp_mode(&wave, COMP, small), WARP_NATIVE);
    wave.subgroup_ops = VK_SUBGROUP_FEATURE_QUAD_BIT;
    CHECK_EQ(vk_caps_need(&wave, "subgroup:quad", FRAG), 1);
    CHECK_EQ(vk_caps_need(&wave, "subgroup:quad", VK_SHADER_STAGE_VERTEX_BIT), 0);
    wave.quad_all_stages = 1;
    CHECK_EQ(vk_caps_need(&wave, "subgroup:quad", VK_SHADER_STAGE_VERTEX_BIT), 1);

    // a compute workgroup against the least Vulkan guarantees: 128 invocations, 128 x 128 x 64, 16 KiB shared
    VkCaps least = {0};
    least.limits.maxComputeWorkGroupInvocations = 128, least.limits.maxComputeSharedMemorySize = 16384;
    least.limits.maxComputeWorkGroupSize[0] = 128, least.limits.maxComputeWorkGroupSize[1] = 128;
    least.limits.maxComputeWorkGroupSize[2] = 64;
    VkCaps big = least;
    big.limits.maxComputeWorkGroupInvocations = 1024, big.limits.maxComputeWorkGroupSize[0] = 1024;
    big.limits.maxComputeWorkGroupSize[1] = 1024;
    static const uint32_t W32[3] = {32, 1, 1}, W16[3] = {16, 16, 1}, W1024[3] = {32, 32, 1}, WIDE[3] = {256, 1, 1};
    char why[160];
    CHECK(vk_caps_compute_fits(&least, W32, 1024, why, sizeof why));   // the game's 72 programs of 32 x 1 x 1
    CHECK(!vk_caps_compute_fits(&least, W16, 0, why, sizeof why));     // 256 invocations: past a 128 device
    CHECK(strstr(why, "128 invocations") && strstr(why, "16 x 16 x 1"));
    CHECK(vk_caps_compute_fits(&big, W16, 256, why, sizeof why));
    CHECK(vk_caps_compute_fits(&big, W1024, 0, why, sizeof why));
    CHECK(!vk_caps_compute_fits(&least, W1024, 0, why, sizeof why));
    CHECK(!vk_caps_compute_fits(&least, WIDE, 0, why, sizeof why));    // one axis past its limit
    CHECK(strstr(why, "axis 0"));
    CHECK(!vk_caps_compute_fits(&big, W32, 16385, why, sizeof why));   // shared memory
    CHECK(strstr(why, "shared memory"));

    // the binding of an attribute without a format: 16 where the device has more than 16 (as always), else a free one
    CHECK_EQ(vk_state_default_binding(0x0007, 32), 16);
    CHECK_EQ(vk_state_default_binding(0xffff, 32), 16);
    CHECK_EQ(vk_state_default_binding(0x0007, 16), 3);
    CHECK_EQ(vk_state_default_binding(0x0005, 16), 1);
    CHECK_EQ(vk_state_default_binding(0x7fff, 16), 15);
    CHECK_EQ(vk_state_default_binding(0xffff, 16), 16);   // none free: the device's count, which the callers refuse
    CHECK_EQ(vk_state_default_binding(0x0001, 8), 1);
    VkGfxKey k = {0};
    CHECK_EQ(vk_state_used_streams(&k), 0u);
    uint32_t w = 0;   // NVN vertex attribute word: stream in bits 0-3, offset 7-20, format 21-28 (vk_state.c)
    w |= 5u | (1u << 21);
    k.vattr[2] = w;
    CHECK_EQ(vk_state_used_streams(&k), 1u << 5);
    k.vattr[3] = 9u;   // a stream with no format: not carried
    CHECK_EQ(vk_state_used_streams(&k), 1u << 5);

    // sampler LOD bias inside the device's limit (Vulkan guarantees 2), NaN reads 0; depth bounds inside 0..1
    CHECK(vk_state_lod_bias(1.5f, 2.0f) == 1.5f);
    CHECK(vk_state_lod_bias(8.0f, 2.0f) == 2.0f);
    CHECK(vk_state_lod_bias(-9.5f, 2.0f) == -2.0f);
    CHECK(vk_state_lod_bias(NAN, 2.0f) == 0.0f);
    float b[2], o[2];
    b[0] = 0.25f, b[1] = 0.75f;
    vk_state_depth_bounds(b, o);
    CHECK(o[0] == 0.25f && o[1] == 0.75f);
    b[0] = -1.0f, b[1] = 3.0f;
    vk_state_depth_bounds(b, o);
    CHECK(o[0] == 0.0f && o[1] == 1.0f);
    b[0] = 0.8f, b[1] = 0.2f;   // the upper below the lower: the lower
    vk_state_depth_bounds(b, o);
    CHECK(o[0] == 0.8f && o[1] == 0.8f);
    b[0] = NAN, b[1] = 2.0f;
    vk_state_depth_bounds(b, o);
    CHECK(o[0] == 0.0f && o[1] == 1.0f);
}

// doc: docs/dev/reference/vk-backend.md#optional-scene-quality
static void t_scene_quality(Cpu *c) {
    (void)c;
    VkTexView z = {.depth = 1};
    VkRec r = {.depth = &z};
    VkRect2D s = {{16, 8}, {128, 256}}, p = vk_exec_scissor(&r, s);
    CHECK(p.offset.x == 16 && p.offset.y == 8 && p.extent.width == 128 && p.extent.height == 256);
    z.shadow_hd = 1;
    p = vk_exec_scissor(&r, s);
    CHECK(p.offset.x == 32 && p.offset.y == 16 && p.extent.width == 256 && p.extent.height == 512);
    p = vk_exec_scissor(&r, (VkRect2D){{-8, 1020}, {16, UINT32_MAX}});
    CHECK(p.offset.x == 0 && p.offset.y == 2040 && p.extent.width == 16 && p.extent.height == 8);
    p = vk_exec_scissor(&r, (VkRect2D){{1024, 1024}, {UINT32_MAX, UINT32_MAX}});
    CHECK(!p.extent.width && !p.extent.height);
}

// Objects let go while a job may still use them: destroyed at once when no job or a completed one used them, else
// when the completion thread reaches that job, the one being recorded included; nothing waits for the GPU. Before
// 2026-12-20 each module waited for its last job on the replay thread instead (five copies of that wait).
// doc: docs/dev/reference/vk-memory.md#objects-let-go-during-a-job
static unsigned g_retired[4];
static void note_retired(void *arg) { g_retired[(uintptr_t)arg]++; }
static void t_vk_retire(Cpu *c) {
    (void)c;
    vk_retire_restart();
    memset(g_retired, 0, sizeof g_retired);
    vk_retire_call(note_retired, (void *)0, 0);   // used by no job
    CHECK_EQ(g_retired[0], 1u);
    vk_retire_call(note_retired, (void *)1, 5);   // the job being recorded: kept, not waited for
    vk_retire_call(note_retired, (void *)2, 7);
    CHECK_EQ(g_retired[1], 0u);
    CHECK_EQ(vk_retire_pending(), 2u);
    vk_retire_collect(4);
    CHECK_EQ(g_retired[1], 0u);
    vk_retire_collect(5);
    CHECK_EQ(g_retired[1], 1u);
    CHECK_EQ(g_retired[2], 0u);
    CHECK_EQ(vk_retire_pending(), 1u);
    vk_retire_call(note_retired, (void *)3, 5);   // a job already collected for
    CHECK_EQ(g_retired[3], 1u);
    for (int i = 0; i < 100; i++) vk_retire_call(note_retired, (void *)2, 6 + (unsigned)i % 3);   // past one batch
    vk_retire_collect(7);
    CHECK_EQ(g_retired[2], 68u);   // job 7's first one, then 34 of job 6 and 33 of job 7
    CHECK_EQ(vk_retire_pending(), 33u);   // job 8's
    vk_retire_collect(UINT64_MAX);   // the end of a back end: the GPU idle
    CHECK_EQ(g_retired[2], 101u);
    CHECK_EQ(vk_retire_pending(), 0u);
    vk_retire_call(note_retired, (void *)3, 1000);   // let go after the end: at once
    CHECK_EQ(g_retired[3], 2u);
    VkPostImage none = {0};
    vk_retire_image(&none, 9);   // nothing to destroy: nothing kept
    CHECK_EQ(vk_retire_pending(), 0u);
    vk_retire_restart();
}

// Compare every range to an independent scan through a mix of nested and equal-start allocations.
// doc: docs/dev/reference/vk-backend.md#texture-addresses
static void t_tex_index(Cpu *cpu) {
    enum { N = 601 };
    VkTexIndex index = {0};
    uint64_t start[N], size[N];
    int alive[N] = {0};
    for (int i = 0; i < N; i++) {
        start[i] = (uint64_t)(i * 131 % 349) * 4;
        size[i] = i % 47 == 0 ? 768 : (uint64_t)(i % 51 + 1);
        VkTex *id = (VkTex *)(uintptr_t)(i + 1);
        vk_tex_insert(&index, start[i], size[i], id);
        CHECK(index.ranges[vk_tex_lower(&index, start[i])].tex == id);
        alive[i] = 1;
    }
    for (int pass = 0; pass < 4; pass++) {
        for (uint64_t base = 0; base < 2200; base += 11) {
            uint64_t bytes = base % 35;
            int seen[N] = {0};
            VkTexMatches matches = vk_tex_overlaps(&index, base, bytes);
            for (VkTex *t; (t = vk_tex_next(&matches));) {
                uintptr_t id = (uintptr_t)t;
                CHECK(id && id <= N);
                if (id && id <= N) seen[id - 1]++;
            }
            for (int i = 0; i < N; i++)
                CHECK_EQ(seen[i], alive[i] && bytes && start[i] < base + bytes && base < start[i] + size[i]);
        }
        for (size_t i = index.count; i-- > 0;) {
            uintptr_t id = (uintptr_t)index.ranges[i].tex;
            if (pass < 2 && id % 3 != (uintptr_t)pass) continue;
            alive[id - 1] = 0;
            vk_tex_remove(&index, i);
        }
    }
    CHECK_EQ(index.count, 0);
    VkTex *edge = (VkTex *)(uintptr_t)1;
    vk_tex_insert(&index, UINT64_MAX - 2, 3, edge);
    VkTexMatches matches = vk_tex_overlaps(&index, UINT64_MAX, 2);
    CHECK(vk_tex_next(&matches) == edge && !vk_tex_next(&matches));
    free(index.ranges);
}

// doc: docs/dev/reference/vk-backend.md#barriers
static void t_vk_op_order(Cpu *cpu) {
    (void)cpu;
#define ORDER(n) vk_exec_op_order(NVN_ID_nvnCommandBuffer##n)
    CHECK_EQ(ORDER(Barrier), OP_ORDERS);
    CHECK_EQ(ORDER(DispatchCompute), OP_ORDERS);
    CHECK_EQ(ORDER(BindProgram), OP_STATE);
    CHECK_EQ(ORDER(BindStorageBuffer), OP_STATE);
    CHECK_EQ(ORDER(SetRenderTargets), OP_STATE);
    CHECK_EQ(ORDER(PushDebugGroup), OP_STATE);
    CHECK_EQ(ORDER(CopyBufferToBuffer), OP_TRANSFER);
    CHECK_EQ(ORDER(ClearTexture), OP_TRANSFER);
    CHECK_EQ(ORDER(DrawArrays), OP_OTHER);
    CHECK_EQ(ORDER(DrawElementsBaseVertex), OP_OTHER);
    CHECK_EQ(ORDER(FenceSync), OP_STATE);
    CHECK_EQ(ORDER(DispatchComputeIndirect), OP_OTHER);   // no handler
    CHECK_EQ(vk_exec_op_order(NVN_ID_COUNT), OP_OTHER);
#undef ORDER
}

const SelfTest st_vk_parts[] = {
    {"gfx-vk-tex-index", NULL, t_tex_index},
    {"gfx-vk-scene-quality", NULL, t_scene_quality},
    {"gfx-vk-spirv", NULL, t_vk_spirv},
    {"gfx-vk-indirect", NULL, t_vk_indirect},
    {"gfx-vk-viewport", NULL, t_vk_viewport},
    {"gfx-vk-pipe-keys", NULL, t_vk_pipe_keys},
    {"gfx-vk-pipe-states", NULL, t_vk_pipe_states},
    {"gfx-vk-caps", NULL, t_vk_caps},
    {"gfx-vk-retire", NULL, t_vk_retire},
    {"gfx-vk-op-order", NULL, t_vk_op_order},
    {NULL, NULL, NULL},
};
