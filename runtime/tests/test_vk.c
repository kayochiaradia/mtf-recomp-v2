// Self-tests of the Vulkan back end: a small capture made here (no game data: its own two shaders, a 64x64 picture)
// played through Vulkan by the replayer, then its results read back: clears, indexed 8-bit and quad draws, a
// textured draw through the texture and sampler pools, a copy to a buffer, reports and an event, and the screenshot.
// Frames 2 and 3 check what the GPU reads as the pools change between and within submissions: a uniform block the
// CPU rewrites before frame 3 (a pool mirror's page copy), one the GPU writes by a copy before the draw reading it
// (read where the GPU wrote it), whatever --vk-pools chose (vk-memory.md#mirrors); and a strip coloured by its fragment
// program's own constants (bank 1), which the capture's SHADER record carries (nvn-objects.md#programs).
// Skipped, with the reason, on a PC without a usable Vulkan device. doc: docs/dev/reference/replay.md#the-self-test
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/log.h"
#include "base/mem_account.h"
#include "base/mem_wait.h"
#include "memory/mem.h"
#include "nvn/gfx_backend.h"
#include "nvn/nvn.h"
#include "nvn/nvn_cmd.h"
#include "nvn/nvn_ids.h"
#include "nvn/nvn_layout.h"
#include "nvn/nvn_obj.h"
#include "platform/platform.h"
#include "replay/replay.h"
#include "selftest.h"
#include "vk/vk_astc.h"
#include "vk/vk_backend.h"
#include "vk/vk_int.h"
#include "vk/vk_exec.h"
#include "vk/vk_pool_import.h"
#include "vk/vk_record.h"
#include "test_vk_view.h"

// The shaders, compiled from this GLSL with glslangValidator -V --target-env vulkan1.3 (Vulkan SDK 1.4.363):
//   vertex:   layout(location = 0) in vec4 a; void main() { gl_Position = vec4(a.xy, 0.0, 1.0); }
//   fragment: layout(set = 0, binding = 0, std140) uniform U { vec4 color; vec4 mode; } u;
//             layout(set = 0, binding = 1) uniform sampler2D t; layout(location = 0) out vec4 o;
//             void main() { o = u.mode.x > 0.5 ? texture(t, vec2(0.5)) : u.color; }
static const uint32_t VS_SPV[211] = {
    0x07230203, 0x00010600, 0x0008000b, 0x0000001c, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001,
    0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000000,
    0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x00000011, 0x00030003, 0x00000002, 0x000001c2, 0x00040005,
    0x00000004, 0x6e69616d, 0x00000000, 0x00060005, 0x0000000b, 0x505f6c67, 0x65567265, 0x78657472, 0x00000000,
    0x00060006, 0x0000000b, 0x00000000, 0x505f6c67, 0x7469736f, 0x006e6f69, 0x00070006, 0x0000000b, 0x00000001,
    0x505f6c67, 0x746e696f, 0x657a6953, 0x00000000, 0x00070006, 0x0000000b, 0x00000002, 0x435f6c67, 0x4470696c,
    0x61747369, 0x0065636e, 0x00070006, 0x0000000b, 0x00000003, 0x435f6c67, 0x446c6c75, 0x61747369, 0x0065636e,
    0x00030005, 0x0000000d, 0x00000000, 0x00030005, 0x00000011, 0x00000061, 0x00030047, 0x0000000b, 0x00000002,
    0x00050048, 0x0000000b, 0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000000b, 0x00000001, 0x0000000b,
    0x00000001, 0x00050048, 0x0000000b, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000000b, 0x00000003,
    0x0000000b, 0x00000004, 0x00040047, 0x00000011, 0x0000001e, 0x00000000, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004,
    0x00040015, 0x00000008, 0x00000020, 0x00000000, 0x0004002b, 0x00000008, 0x00000009, 0x00000001, 0x0004001c,
    0x0000000a, 0x00000006, 0x00000009, 0x0006001e, 0x0000000b, 0x00000007, 0x00000006, 0x0000000a, 0x0000000a,
    0x00040020, 0x0000000c, 0x00000003, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000003, 0x00040015,
    0x0000000e, 0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f, 0x00000000, 0x00040020, 0x00000010,
    0x00000001, 0x00000007, 0x0004003b, 0x00000010, 0x00000011, 0x00000001, 0x00040017, 0x00000012, 0x00000006,
    0x00000002, 0x0004002b, 0x00000006, 0x00000015, 0x00000000, 0x0004002b, 0x00000006, 0x00000016, 0x3f800000,
    0x00040020, 0x0000001a, 0x00000003, 0x00000007, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003,
    0x000200f8, 0x00000005, 0x0004003d, 0x00000007, 0x00000013, 0x00000011, 0x0007004f, 0x00000012, 0x00000014,
    0x00000013, 0x00000013, 0x00000000, 0x00000001, 0x00050051, 0x00000006, 0x00000017, 0x00000014, 0x00000000,
    0x00050051, 0x00000006, 0x00000018, 0x00000014, 0x00000001, 0x00070050, 0x00000007, 0x00000019, 0x00000017,
    0x00000018, 0x00000015, 0x00000016, 0x00050041, 0x0000001a, 0x0000001b, 0x0000000d, 0x0000000f, 0x0003003e,
    0x0000001b, 0x00000019, 0x000100fd, 0x00010038,
};
static const uint32_t FS_SPV[264] = {
    0x07230203, 0x00010600, 0x0008000b, 0x00000029, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001,
    0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0008000f, 0x00000004,
    0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000c, 0x0000001e, 0x00030010, 0x00000004, 0x00000007,
    0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000, 0x00030005, 0x00000009,
    0x0000006f, 0x00030005, 0x0000000a, 0x00000055, 0x00050006, 0x0000000a, 0x00000000, 0x6f6c6f63, 0x00000072,
    0x00050006, 0x0000000a, 0x00000001, 0x65646f6d, 0x00000000, 0x00030005, 0x0000000c, 0x00000075, 0x00030005,
    0x0000001e, 0x00000074, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00030047, 0x0000000a, 0x00000002,
    0x00050048, 0x0000000a, 0x00000000, 0x00000023, 0x00000000, 0x00050048, 0x0000000a, 0x00000001, 0x00000023,
    0x00000010, 0x00040047, 0x0000000c, 0x00000021, 0x00000000, 0x00040047, 0x0000000c, 0x00000022, 0x00000000,
    0x00040047, 0x0000001e, 0x00000021, 0x00000001, 0x00040047, 0x0000001e, 0x00000022, 0x00000000, 0x00020013,
    0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007,
    0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008, 0x00000009,
    0x00000003, 0x0004001e, 0x0000000a, 0x00000007, 0x00000007, 0x00040020, 0x0000000b, 0x00000002, 0x0000000a,
    0x0004003b, 0x0000000b, 0x0000000c, 0x00000002, 0x00040015, 0x0000000d, 0x00000020, 0x00000001, 0x0004002b,
    0x0000000d, 0x0000000e, 0x00000001, 0x00040015, 0x0000000f, 0x00000020, 0x00000000, 0x0004002b, 0x0000000f,
    0x00000010, 0x00000000, 0x00040020, 0x00000011, 0x00000002, 0x00000006, 0x0004002b, 0x00000006, 0x00000014,
    0x3f000000, 0x00020014, 0x00000015, 0x00040020, 0x00000017, 0x00000007, 0x00000007, 0x00090019, 0x0000001b,
    0x00000006, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x0003001b, 0x0000001c,
    0x0000001b, 0x00040020, 0x0000001d, 0x00000000, 0x0000001c, 0x0004003b, 0x0000001d, 0x0000001e, 0x00000000,
    0x00040017, 0x00000020, 0x00000006, 0x00000002, 0x0005002c, 0x00000020, 0x00000021, 0x00000014, 0x00000014,
    0x0004002b, 0x0000000d, 0x00000024, 0x00000000, 0x00040020, 0x00000025, 0x00000002, 0x00000007, 0x00050036,
    0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003b, 0x00000017, 0x00000018,
    0x00000007, 0x00060041, 0x00000011, 0x00000012, 0x0000000c, 0x0000000e, 0x00000010, 0x0004003d, 0x00000006,
    0x00000013, 0x00000012, 0x000500ba, 0x00000015, 0x00000016, 0x00000013, 0x00000014, 0x000300f7, 0x0000001a,
    0x00000000, 0x000400fa, 0x00000016, 0x00000019, 0x00000023, 0x000200f8, 0x00000019, 0x0004003d, 0x0000001c,
    0x0000001f, 0x0000001e, 0x00050057, 0x00000007, 0x00000022, 0x0000001f, 0x00000021, 0x0003003e, 0x00000018,
    0x00000022, 0x000200f9, 0x0000001a, 0x000200f8, 0x00000023, 0x00050041, 0x00000025, 0x00000026, 0x0000000c,
    0x00000024, 0x0004003d, 0x00000007, 0x00000027, 0x00000026, 0x0003003e, 0x00000018, 0x00000027, 0x000200f9,
    0x0000001a, 0x000200f8, 0x0000001a, 0x0004003d, 0x00000007, 0x00000028, 0x00000018, 0x0003003e, 0x00000009,
    0x00000028, 0x000100fd, 0x00010038,
};
static const char VS_JSON[] = "{\"format\": 1, \"stage\": \"vertex\", \"bindings\": [], "
                              "\"io\": {\"inputs\": [{\"location\": 0, \"generic\": 0}]}}";
static const char FS_JSON[] =
    "{\"format\": 1, \"stage\": \"fragment\", \"bindings\": ["
    "{\"binding\": 0, \"kind\": \"uniform_bank\", \"bank\": 3, \"fixed_bytes\": [0, 16]}, "
    "{\"binding\": 1, \"kind\": \"texture\", \"type\": \"sampler2D\", \"handle\": {\"bank\": 2, \"byte\": 32}}], "
    "\"state\": {\"targets_mask\": \"0xf\"}}";
// The same fragment program reading its block from bank 1, the shader's own constants
static const char FS1_JSON[] =
    "{\"format\": 1, \"stage\": \"fragment\", \"bindings\": ["
    "{\"binding\": 0, \"kind\": \"uniform_bank\", \"bank\": 1, \"fixed_bytes\": [0, 16]}, "
    "{\"binding\": 1, \"kind\": \"texture\", \"type\": \"sampler2D\", \"handle\": {\"bank\": 2, \"byte\": 32}}], "
    "\"state\": {\"targets_mask\": \"0xf\"}}";

#define A 0x100000000ull   // pool A: CPU-visible (vertices, indices, uniforms, pools, a texture, the read-back)
#define B 0x200000000ull   // pool B: GPU only (the render target)
#define POOL_SIZE 0x100000ull
#define RT_VIEW 1
#define RT_SRGB_VIEW 7                 // the same bytes read as sRGB during the pause copy
#define TEX_VIEW 2
#define BLIT_RGBA 3
#define BLIT_FLOAT 4                   // the same storage seen in the pause background's packed float format
#define LAZY_TEX_VIEW 5                // prefilled texture in the GPU-only pool, never bound as a buffer
#define SAMPLER_ID 1
#define VS_ID 101
#define FS_ID 102
#define FS1_ID 103                     // FS1_JSON: its colour from its own constants
#define PROGRAM 7
#define PROGRAM1 8                     // VS and FS1
#define READBACK (A + 0x80000)
#define READBACK2 (A + 0x90000)        // frame 2's picture
#define READBACK3 (A + 0xA0000)        // frame 3's
#define BLIT_READBACK (A + 0xB0000)
#define BANK_READBACK (A + 0xC0000)
#define UBO_GPU (A + 0x20000)          // a uniform block the GPU writes (copied from UBO_SRC), in its own 64 KiB
#define UBO_SRC (A + 0x21000)
#define IND_ARGS (A + 0x3100)          // an indirect draw's record: the bottom-right strip of frames 2 and 3

typedef struct { FILE *f; uint64_t words[64]; int n; } Cap;

static void rec(Cap *c, uint32_t type, const void *a, uint32_t na, const void *b, uint32_t nb) {
    uint32_t h[2] = {type, na + nb};
    fwrite(h, 4, 2, c->f), fwrite(a, 1, na, c->f);
    if (nb) fwrite(b, 1, nb, c->f);
}

// ---- the commands of the one submission
static uint8_t g_ops[4096];
static uint32_t g_nops, g_count;
static void op(int id, int n, ...) {
    va_list ap;
    va_start(ap, n);
    NvnOp h = {(uint16_t)id, (uint16_t)(n + 1), NVN_OP_RESOLVED};
    memcpy(g_ops + g_nops, &h, 8), g_nops += 8;
    for (int i = 0; i < n; i++) {
        uint64_t w = va_arg(ap, uint64_t);
        memcpy(g_ops + g_nops, &w, 8), g_nops += 8;
    }
    va_end(ap);
    g_count++;
}
#define OP(name, ...) op(NVN_ID_nvnCommandBuffer##name, (int)(sizeof((uint64_t[]){__VA_ARGS__}) / 8), __VA_ARGS__)
static uint64_t f2(float a, float b) {
    uint32_t u[2];
    memcpy(&u[0], &a, 4), memcpy(&u[1], &b, 4);
    return (uint64_t)u[1] << 32 | u[0];
}
static uint64_t i2(int32_t a, int32_t b) { return (uint64_t)(uint32_t)b << 32 | (uint32_t)a; }

static void commands(void) {
    g_nops = g_count = 0;
    OP(SetTexturePool, A + 0x10000, 16ull);
    OP(SetSamplerPool, A + 0x11000, 16ull);
    OP(SetRenderTargets, 1ull, (uint64_t)RT_VIEW, 0ull);
    OP(SetViewport, 0ull, 0ull, 64ull, 64ull);
    OP(SetScissor, 0ull, 0ull, 64ull, 64ull);
    OP(ClearTexture, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), f2(1, 0), f2(0, 1), 15ull);   // red
    OP(BindProgram, (uint64_t)PROGRAM, 3ull);
    uint32_t attr = (uint32_t)NVN_FORMAT_RG32F << 21 | 1u << 6;   // stream 0, offset 0
    OP(BindVertexAttribState, 1ull, (uint64_t)attr);
    OP(BindVertexStreamState, 1ull, 8ull);   // stride 8
    OP(BindVertexBuffer, 0ull, A, 256ull);
    OP(BindUniformBuffer, 1ull, 0ull, A + 0x2000, 32ull);   // green
    OP(DrawElements, 4ull, 0ull, 6ull, A + 0x1000);         // triangles, 8-bit indices: x 0..15
    OP(BindUniformBuffer, 1ull, 0ull, A + 0x2100, 32ull);   // blue
    OP(SetRasterizerDiscard, 1ull);
    OP(DrawElements, 4ull, 0ull, 6ull, A + 0x1000);         // discard this blue redraw: x 0..15 must stay green
    OP(SetRasterizerDiscard, 0ull);
    OP(DrawArrays, 7ull, 4ull, 4ull);                       // a quad: the top-right quarter
    OP(BindUniformBuffer, 1ull, 0ull, A + 0x2200, 32ull);   // the texture
    OP(BindTexture, 1ull, 0ull, 5ull | 3ull << 20);
    OP(DrawArrays, 5ull, 8ull, 4ull);                       // a strip: the bottom-right quarter
    OP(Barrier, 0ull);
    OP(CopyTextureToBuffer, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), READBACK, 0ull);
    OP(ClearTexture, (uint64_t)BLIT_RGBA, i2(0, 0), i2(0, 64), i2(64, 1), f2(0, 0), f2(0, 0), 15ull);
    OP(CopyTextureToTexture, (uint64_t)RT_SRGB_VIEW, i2(0, 0), i2(0, 64), i2(64, 1),
       (uint64_t)BLIT_FLOAT, i2(0, 0), i2(0, 64), i2(64, 1), 1ull);
    OP(CopyTextureToBuffer, (uint64_t)BLIT_FLOAT, i2(0, 0), i2(0, 64), i2(64, 1), BLIT_READBACK, 0ull);
    // A partial, scaled nearest copy mirrored in both axes, leaving the other packed pixels intact.
    OP(CopyTextureToTexture, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1),
       (uint64_t)BLIT_FLOAT, i2(16, 8), i2(0, 32), i2(32, 1),
       (uint64_t)(NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT));
    OP(CopyTextureToBuffer, (uint64_t)BLIT_FLOAT, i2(0, 0), i2(0, 64), i2(64, 1), BLIT_READBACK + 0x8000, 0ull);
    // A copy implemented by a draw must return the previous pipeline, descriptors and dynamic state to this strip.
    OP(ClearTexture, (uint64_t)RT_VIEW, i2(40, 40), i2(0, 12), i2(12, 1), f2(0, 0), f2(0, 0), 15ull);
    OP(DrawArrays, 5ull, 8ull, 4ull);
    // Convert one pixel back through the float view and check that its neighbour keeps its colour.
    OP(CopyTextureToTexture, (uint64_t)BLIT_FLOAT, i2(8, 40), i2(0, 1), i2(1, 1),
       (uint64_t)RT_VIEW, i2(24, 40), i2(0, 1), i2(1, 1), 1ull);
    OP(CopyTextureToBuffer, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), BLIT_READBACK + 0x4000, 0ull);
    OP(ReportValue, 0xC0FFEEull, A + 0x3000);
    OP(ReportCounter, 0ull, A + 0x3010);
    OP(SignalEvent, A + 0x3020, 0ull, 0ull, 0ull, 0ull, 77ull);
}

// Frames 2 and 3: the left strip with the uniform block at A + 0x2000 (green, yellow in frame 3), the top-right quad
// with UBO_GPU after a GPU copy into it (white, magenta in frame 3), the textured strip as an indirect draw
// (vk-backend.md#indirect-draws); the picture to readback.
static void commands_later(uint64_t readback) {
    g_nops = g_count = 0;
    OP(SetTexturePool, A + 0x10000, 16ull);
    OP(SetSamplerPool, A + 0x11000, 16ull);
    OP(SetRenderTargets, 1ull, (uint64_t)RT_VIEW, 0ull);
    OP(SetViewport, 0ull, 0ull, 64ull, 64ull);
    OP(SetScissor, 0ull, 0ull, 64ull, 64ull);
    OP(ClearTexture, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), f2(1, 0), f2(0, 1), 15ull);
    OP(BindProgram, (uint64_t)PROGRAM, 3ull);
    OP(BindVertexAttribState, 1ull, (uint64_t)((uint32_t)NVN_FORMAT_RG32F << 21 | 1u << 6));
    OP(BindVertexStreamState, 1ull, 8ull);
    OP(BindVertexBuffer, 0ull, A, 256ull);
    OP(BindUniformBuffer, 1ull, 0ull, A + 0x2000, 32ull);
    OP(DrawElements, 4ull, 0ull, 6ull, A + 0x1000);
    OP(CopyBufferToBuffer, UBO_SRC, UBO_GPU, 32ull, 0ull);
    OP(Barrier, 0ull);
    OP(BindUniformBuffer, 1ull, 0ull, UBO_GPU, 32ull);
    OP(DrawArrays, 7ull, 4ull, 4ull);
    OP(BindUniformBuffer, 1ull, 0ull, A + 0x2200, 32ull);
    OP(BindTexture, 1ull, 0ull, 5ull | 3ull << 20);
    OP(DrawArraysIndirect, 5ull, IND_ARGS);   // the same strip, its arguments read by the GPU
    OP(BindProgram, (uint64_t)PROGRAM1, 3ull);
    // Draw each half with the same inline bank and descriptors. The second half needs the recorded set.
    OP(SetScissor, 0ull, 0ull, 24ull, 64ull);
    OP(DrawArrays, 5ull, 12ull, 4ull);
    OP(SetScissor, 24ull, 0ull, 40ull, 64ull);
    OP(BindVertexBuffer, 0ull, A + 96, 32ull); // same buffer, new offset and range: vertices 12..15 move to 0..3
    OP(DrawArrays, 5ull, 0ull, 4ull);
    OP(SetScissor, 0ull, 0ull, 64ull, 64ull);
    OP(Barrier, 0ull);
    OP(CopyTextureToBuffer, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), readback, 0ull);
}

static void submit_crop(Cap *c, uint64_t frame, int view, int w, int h) {
    uint64_t sh[2] = {1, (uint64_t)g_count};
    rec(c, 7, sh, 16, g_ops, g_nops);
    uint64_t pr[2] = {1, frame};
    int32_t pv[6] = {view, 0, 0, w, h, 1};
    uint64_t when = 0;
    uint8_t pbody[48];
    memcpy(pbody, pr, 16), memcpy(pbody + 16, pv, 24), memcpy(pbody + 40, &when, 8);
    rec(c, 8, pbody, 48, NULL, 0);
}

static void submit_present(Cap *c, uint64_t frame) { submit_crop(c, frame, RT_VIEW, 64, 64); }

static void texview(Cap *c, uint32_t id, uint32_t w, uint32_t h, uint64_t gpu, int format, uint64_t *size) {
    NvnTexDesc d = {0};
    d.target = NVN_TEXTURE_TARGET_2D, d.format = format, d.width = w, d.height = h, d.depth = 1, d.levels = 1;
    NvnLayout L;
    nvn_layout(&d, &L);
    int32_t i[25] = {(int32_t)id, d.target, d.format, 0, 0, (int32_t)w, (int32_t)h, 1, 1, 0, d.target, d.format, 0,
                     NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_G, NVN_TEXTURE_SWIZZLE_B, NVN_TEXTURE_SWIZZLE_A, 0, 0, 0,
                     0, (int32_t)L.bpb, L.tile_h | L.tile_d << 8 | L.linear << 16, (int32_t)L.layers, (int32_t)L.align};
    uint64_t q[3] = {gpu, L.size, L.layer_size};
    rec(c, 3, i, sizeof i, q, sizeof q);
    *size = L.size;
}

static void memory(Cap *c, uint64_t gpu, const void *p, uint64_t n) {
    uint64_t h[2] = {gpu, n};
    rec(c, 9, h, 16, p, (uint32_t)n);
}

static void shader(Cap *c, uint64_t id, int stage, uint8_t key_byte, const void *c1, uint32_t c1_size) {
    uint8_t body[52 + 0x100 + 16] = {0};
    int32_t st[3] = {stage, 0x100, 16};
    memcpy(body, &id, 8), memcpy(body + 8, st, 12), memset(body + 20, key_byte, 32);
    rec(c, 5, body, sizeof body, c1, c1_size);   // version 3: the shader's own constants end the record
}

static int write_capture_with(const char *path, void (*frames)(Cap *c)) {
    Cap c = {fopen(path, "wb")};
    if (!c.f) return 0;
    fwrite("NVNCAP01", 1, 8, c.f);
    uint32_t v[2] = {3, 0};
    fwrite(v, 4, 2, c.f);
    uint8_t nb[256];
    for (int id = 0; id < NVN_ID_COUNT; id++) {
        const char *sig = nvn_cmd_sig(id), *name = nvn_cmd_name(id);
        if (!sig) continue;
        uint16_t i = (uint16_t)id;
        uint8_t nl = (uint8_t)strlen(name), sl = (uint8_t)strlen(sig);
        memcpy(nb, &i, 2), nb[2] = nl, nb[3] = sl, memcpy(nb + 4, name, nl), memcpy(nb + 4 + nl, sig, sl);
        rec(&c, 1, nb, 4u + nl + sl, NULL, 0);
    }
    int32_t dev[3] = {0, NVN_DEPTH_MODE_NEAR_IS_ZERO, NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT};
    rec(&c, 14, dev, 12, NULL, 0);
    uint64_t pa[3] = {1, A, POOL_SIZE}, pb[3] = {2, B, POOL_SIZE};
    uint32_t fa[2] = {NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED, 1};
    uint32_t fb[2] = {NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED, 1};
    rec(&c, 2, pa, 24, fa, 8), rec(&c, 2, pb, 24, fb, 8);
    uint64_t rt_size, tex_size;
    texview(&c, RT_VIEW, 64, 64, B, NVN_FORMAT_RGBA8, &rt_size);
    texview(&c, RT_SRGB_VIEW, 64, 64, B, NVN_FORMAT_RGBA8_SRGB, &rt_size);
    texview(&c, BLIT_RGBA, 64, 64, B + 0x10000, NVN_FORMAT_RGBA8, &rt_size);
    texview(&c, BLIT_FLOAT, 64, 64, B + 0x10000, NVN_FORMAT_R11G11B10F, &rt_size);
    texview(&c, TEX_VIEW, 8, 8, A + 0x40000, NVN_FORMAT_RGBA8, &tex_size);
    uint8_t smp[4 + NVN_SAMPLER_STATE_BYTES] = {0};
    uint32_t sid = SAMPLER_ID;
    float maxlod = 1000.0f, aniso = 1.0f;
    memcpy(smp, &sid, 4), memcpy(smp + 4 + 4, &maxlod, 4), memcpy(smp + 4 + 12, &aniso, 4);
    smp[4 + 36] = 0x77, smp[4 + 37] = 0x07;   // clamp to edge; nearest filters
    rec(&c, 4, smp, sizeof smp, NULL, 0);
    float cyan[8] = {0, 1, 1, 1, 0, 0, 0, 0};   // FS1's constants: colour, mode
    shader(&c, VS_ID, 0, 0xa1, NULL, 0), shader(&c, FS_ID, 1, 0xb2, NULL, 0), shader(&c, FS1_ID, 1, 0xc3, cyan, 32);
    uint64_t prog[10] = {PROGRAM, 3 | (uint64_t)1 << 32, VS_ID, FS_ID}, prog1[10] = {PROGRAM1, 3 | (uint64_t)1 << 32,
                                                                                     VS_ID, FS1_ID};
    rec(&c, 6, prog, 80, NULL, 0), rec(&c, 6, prog1, 80, NULL, 0);
    // pool A's contents
    float vtx[16][2] = {{-1, -1},    {-0.5f, -1}, {-0.5f, 1},   {-1, 1},   // left strip, x 0..15
                        {0, 0},      {1, 0},      {1, 1},       {0, 1},    // quad: x 0..1, y 0..1
                        {0, -1},     {1, -1},     {0, 0},       {1, 0},    // strip: x 0..1, y -1..0
                        {-0.5f, -1}, {0, -1},     {-0.5f, 0},   {0, 0}};   // strip: x 16..31, y -1..0 (FS1)
    uint8_t idx[6] = {0, 1, 2, 0, 2, 3};
    float ubo[3][8] = {{0, 1, 0, 1, 0, 0, 0, 0}, {0, 0, 1, 1, 0, 0, 0, 0}, {0, 0, 0, 0, 1, 0, 0, 0}};
    NvnDescriptor td = {NVN_DESC_TEXTURE, TEX_VIEW, {0}}, sd = {NVN_DESC_SAMPLER, SAMPLER_ID, {0}};
    memory(&c, A, vtx, sizeof vtx), memory(&c, A + 0x1000, idx, sizeof idx);
    uint32_t ind[4] = {4, 1, 8, 0};   // NVNdrawArraysIndirectData: count, instances, first, base instance
    memory(&c, IND_ARGS, ind, sizeof ind);
    for (int i = 0; i < 3; i++) memory(&c, A + 0x2000 + 0x100 * (uint64_t)i, ubo[i], sizeof ubo[i]);
    memory(&c, A + 0x10000 + 5 * 32, &td, 32), memory(&c, A + 0x11000 + 3 * 32, &sd, 32);
    uint8_t *tex = malloc(tex_size);
    for (uint64_t i = 0; i < tex_size; i += 4) tex[i] = 0x80, tex[i + 1] = 0x40, tex[i + 2] = 0x20, tex[i + 3] = 0xff;
    memory(&c, A + 0x40000, tex, tex_size);
    texview(&c, LAZY_TEX_VIEW, 8, 8, B + 0x40000, NVN_FORMAT_RGBA8, &tex_size);
    memset(tex, 0x71, tex_size);
    memory(&c, B + 0x40000, tex, tex_size);
    free(tex);
    frames(&c);
    return fclose(c.f) == 0;
}

// The two viewports reuse the scene and post allocations. Each has a separate depth target.

static void view_draw(uint64_t target, uint64_t depth, uint64_t program, uint64_t texture, uint64_t uniform,
                      uint64_t x, uint64_t y, uint64_t w, uint64_t h) {
    OP(SetRenderTargets, 1ull, target, depth);
    OP(SetViewport, x, y, w, h);
    OP(SetScissor, x, y, w, h);
    OP(BindDepthStencilState, depth ? 0x83ull : 0x80ull);   // ALWAYS; test and write when a depth target is bound
    OP(BindProgram, program, 3ull);
    OP(BindTexture, 1ull, 0ull, texture | 3ull << 20);
    OP(BindUniformBuffer, 1ull, 0ull, uniform, 32ull);
    OP(DrawArrays, 5ull, 0ull, 4ull);
}

// A complete, known pass list lets the fixture evaluate at the earlier read boundary. The three synthetic
// queue IDs label those boundaries for the test driver. Ordinary replay has no such annotations.
static void known_view_frame(Cap *c, int copy) {
    NvnDescriptor td = {NVN_DESC_TEXTURE, copy ? V_POST : V_SCENE, {0}};
    memory(c, A + 0x10000 + 11 * 32, &td, sizeof td);
    g_nops = g_count = 0;
    for (unsigned camera = 1; camera <= 3; camera++) {
        int inset = camera == 3;
        unsigned origin = inset ? 12 : 0, width = inset ? 12 : 32;
        OP(SetDepthRange, inset ? 0x3f400000ull : 0x3e800000ull, 0x3f800000ull);
        view_draw(V_SCENE, camera == 1 ? V_Z0 : V_Z1, PROGRAM, 5,
                  A + (inset ? 0x2400 : camera == 1 ? 0x2000 : 0x2100), origin, origin, width, width);
        uint64_t submit[] = {100 + camera, g_count};
        rec(c, 7, submit, sizeof submit, g_ops, g_nops);
        g_nops = g_count = 0;
        view_draw(V_WINDOW, 0, V_COMPOSITE_PROGRAM, 11, A + 0x2200, inset ? 4 : (camera - 1) * 32,
                  inset ? 4 : 0, width, width);
    }
    view_draw(V_WINDOW, 0, PROGRAM1, 5, A + 0x2000, 8, 8, 12, 8);
    submit_crop(c, 7, V_WINDOW, 64, 32);
}

static void view_frames(Cap *c, int copy) {
    uint64_t size, read_mode = A + 0x2200;
    texview(c, V_SCENE, 32, 32, B + 0x50000, NVN_FORMAT_RGBA8, &size);
    texview(c, V_ALIAS, 32, 32, B + 0x50000, NVN_FORMAT_RGBA8_SRGB, &size);
    texview(c, V_POST, 32, 32, B + 0x60000, NVN_FORMAT_RGBA8, &size);
    texview(c, V_WINDOW, 80, 48, B + 0x70000, NVN_FORMAT_RGBA8, &size);
    for (int i = 0; i < 3; i++) texview(c, V_Z0 + i, 32, 32, B + 0x80000 + i * 0x10000, NVN_FORMAT_DEPTH32F, &size);
    float quad[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    memory(c, A, quad, sizeof quad);
    float inset_color[8] = {1, 0, 0, 0.25f};
    memory(c, A + 0x2400, inset_color, sizeof inset_color);
    int ids[] = {V_ALIAS, V_POST, V_WINDOW};
    for (int i = 0; i < 3; i++) {
        NvnDescriptor td = {NVN_DESC_TEXTURE, (uint32_t)ids[i], {0}};
        memory(c, A + 0x10000 + (6 + i) * 32, &td, sizeof td);
    }
    shader(c, V_COMPOSITE_FS, 1, 0xd4, NULL, 0);
    uint64_t prog[10] = {V_COMPOSITE_PROGRAM, 3 | (uint64_t)1 << 32, VS_ID, V_COMPOSITE_FS};
    rec(c, 6, prog, sizeof prog, NULL, 0);
    for (unsigned frame = 1; frame <= 5; frame++) {
        g_nops = g_count = 0;
        OP(SetTexturePool, A + 0x10000, 16ull);
        OP(SetSamplerPool, A + 0x11000, 16ull);
        OP(BindVertexAttribState, 1ull, (uint64_t)((uint32_t)NVN_FORMAT_RG32F << 21 | 1u << 6));
        OP(BindVertexStreamState, 1ull, 8ull);
        OP(BindVertexBuffer, 0ull, A, sizeof quad * 1ull);
        OP(SetDepthRange, 0x3e800000ull, 0x3f800000ull);   // z = 0 writes 0.25
        view_draw(0, V_SHADOW, PROGRAM, 5, A + 0x2000, 0, 0, 32, 32);
        unsigned views = frame == 1 ? 1 : 2;
        for (unsigned i = 0; i < views; i++) {
            view_draw(V_SCENE, V_Z0 + i, PROGRAM, 5, A + 0x2000 + i * 256, 0, 0, 32, 32);
            view_draw(V_POST, 0, PROGRAM, 6, read_mode, 0, 0, 32, 32);
            view_draw(V_WINDOW, 0, V_COMPOSITE_PROGRAM, 7, read_mode, i * 32, 0, 32, 32);
        }
        if (frame == 3) {
            OP(SetDepthRange, 0x3f400000ull, 0x3f800000ull);   // only the inset writes 0.75
            view_draw(V_WINDOW, V_Z1, PROGRAM, 5, A + 0x2400, 4, 4, 12, 12);
            view_draw(V_WINDOW, 0, PROGRAM1, 5, A + 0x2000, 8, 8, 12, 8);   // HUD covers part of the inset
        }
        if (frame == 4) view_draw(V_POST, 0, PROGRAM, 8, read_mode, 0, 0, 24, 24);   // reads the window
        if (frame == 5) view_draw(V_POST, 0, PROGRAM, 5, read_mode, 0, 0, 32, 32);   // unrelated final writer
        submit_crop(c, frame, V_WINDOW, views * 32, 32);
    }
    // The handheld first reader's measured active and allocated sizes, supplied explicitly by this fixture.
    uint64_t pool[] = {3, B + 0x1000000, 0x1000000};
    uint32_t flags[] = {NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED, 1};
    rec(c, 2, pool, sizeof pool, flags, sizeof flags);
    for (int i = 0; i < 4; i++)
        texview(c, 30 + i, 960, 540, pool[1] + i * 0x400000, i == 3 ? NVN_FORMAT_DEPTH32F : NVN_FORMAT_RGBA8, &size);
    for (int i = 0; i < 2; i++) {
        NvnDescriptor td = {NVN_DESC_TEXTURE, (uint32_t)(30 + i), {0}};
        memory(c, A + 0x10000 + (9 + i) * 32, &td, sizeof td);
    }
    g_nops = g_count = 0;
    view_draw(30, 33, PROGRAM, 5, A + 0x2000, 0, 0, 720, 405);
    view_draw(31, 0, PROGRAM, 9, read_mode, 0, 0, 720, 405);
    view_draw(32, 0, V_COMPOSITE_PROGRAM, 10, read_mode, 0, 0, 720, 405);
    submit_crop(c, 6, 32, 720, 405);
    known_view_frame(c, copy);
    uint64_t frames = 7;
    rec(c, 11, &frames, sizeof frames, NULL, 0);
}

static void view_frames_off(Cap *c) { view_frames(c, 0); }
static void view_frames_copy(Cap *c) { view_frames(c, 1); }

// The synthetic capture's three frames (the header comment): what gfx-vk-replay and the tests made over it check.
static void synthetic_draws(Cap *c) {
    float white[8] = {1, 1, 1, 1, 0, 0, 0, 0}, yellow[8] = {1, 1, 0, 1, 0, 0, 0, 0}, magenta[8] = {1, 0, 1, 1, 0, 0, 0, 0};
    memory(c, UBO_SRC, white, sizeof white);
    commands();
    submit_present(c, 1);
    commands_later(READBACK2);
    submit_present(c, 2);
    // Let the mirror become idle. On the next draw its import must include the CPU rewrite, and the next
    // submission that reads the mirror must see that same change after it catches up.
    g_nops = g_count = 0;
    OP(Barrier, 0ull);
    uint64_t sh[2] = {1, (uint64_t)g_count};
    for (int i = 0; i < 4; i++) rec(c, 7, sh, sizeof sh, g_ops, g_nops);
    memory(c, A + 0x2000, yellow, sizeof yellow);   // the CPU rewrites a block the GPU read (and may hold a copy of)
    memory(c, UBO_SRC, magenta, sizeof magenta);
    NvnDescriptor td = {NVN_DESC_TEXTURE, LAZY_TEX_VIEW, {0}};
    memory(c, A + 0x10000 + 5 * 32, &td, sizeof td);
    commands_later(READBACK3);
    sh[1] = (uint64_t)g_count;
    rec(c, 7, sh, sizeof sh, g_ops, g_nops);
    commands_later(READBACK3 + 0x4000);
    submit_present(c, 3);
}

static void synthetic_frames(Cap *c) {
    synthetic_draws(c);
    uint64_t frames = 3;
    rec(c, 11, &frames, 8, NULL, 0);
}

static int write_capture(const char *path) { return write_capture_with(path, synthetic_frames); }

// One extra submission for gfx-vk-replay: bank 2 at 0x20 holds two handles as the R and B words of a vec4.
static void bank_frames(Cap *c) {
    synthetic_draws(c);
    shader(c, 110, 1, 0xe5, NULL, 0);
    uint64_t program[10] = {11, 3 | (uint64_t)1 << 32, VS_ID, 110};
    rec(c, 6, program, sizeof program, NULL, 0);
    const uint16_t direct_indices[] = {12, 13, 14, 15};
    const uint32_t shared_indices[] = {12, 13, 14, 15, 0x00010000, 0x00030002};
    const uint32_t indirect_args[] = {4, 1, 8, 12, 0}; // four uint16 indices at byte 16, base vertex 12
    memory(c, A + 0x3400, direct_indices, sizeof direct_indices);
    memory(c, A + 0x3500, shared_indices, sizeof shared_indices);
    memory(c, A + 0x3600, indirect_args, sizeof indirect_args);
    g_nops = g_count = 0;
    OP(SetRenderTargets, 1ull, (uint64_t)BLIT_RGBA, 0ull);
    OP(BindProgram, 11ull, 3ull);
    OP(BindVertexBuffer, 0ull, A, 256ull);
    OP(BindTexture, 1ull, 0ull, 0x3f800000ull);
    OP(BindTexture, 1ull, 1ull, 0ull);
    for (unsigned part = 0; part < 3; part++) {
        // Two pipelines share the shader layout. Switch back while changing the texture bank on the third strip.
        OP(BindChannelMaskState, part == 1 ? 0xfffffffbull : 0xffffffffull);
        if (part == 2) {
            OP(BindTexture, 1ull, 0ull, 0ull);
            OP(BindTexture, 1ull, 1ull, 0x3f800000ull);
        }
        OP(SetScissor, 16ull + part * 5, 0ull, 5ull, 64ull);
        if (part == 0) OP(DrawElements, 5ull, 1ull, 4ull, A + 0x3400);
        else if (part == 1) OP(DrawElementsIndirect, 5ull, 1ull, A + 0x3500, A + 0x3600);
        else OP(DrawElements, 5ull, 2ull, 4ull, A + 0x3500); // same offset as indirect, different type
    }
    OP(Barrier, 0ull);
    OP(CopyTextureToBuffer, (uint64_t)BLIT_RGBA, i2(0, 0), i2(0, 64), i2(64, 1), BANK_READBACK, 0ull);
    uint64_t submit[2] = {1, (uint64_t)g_count}, frames = 3;
    rec(c, 7, submit, sizeof submit, g_ops, g_nops);
    rec(c, 11, &frames, sizeof frames, NULL, 0);
}

// One frame for gfx-vk-viewport-fix: the game's viewport (-64, -64, 192 x 192) is three times the 64 x 64 target, a
// quad drawn through it by the vertex program alone (no geometry stage) at NDC x -1/3..0, y -1/3..1/3: the target's
// columns 0..31, every row; green over the clear's red.
#define VP_VTX (A + 0x3200)
static void viewport_frames(Cap *c) {
    float quad[4][2] = {{-1 / 3.0f, -1 / 3.0f}, {0, -1 / 3.0f}, {-1 / 3.0f, 1 / 3.0f}, {0, 1 / 3.0f}};
    memory(c, VP_VTX, quad, sizeof quad);
    g_nops = g_count = 0;
    OP(SetTexturePool, A + 0x10000, 16ull);
    OP(SetSamplerPool, A + 0x11000, 16ull);
    OP(SetRenderTargets, 1ull, (uint64_t)RT_VIEW, 0ull);
    OP(SetViewport, (uint64_t)(uint32_t)-64, (uint64_t)(uint32_t)-64, 192ull, 192ull);
    OP(SetScissor, 0ull, 0ull, 64ull, 64ull);
    OP(ClearTexture, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), f2(1, 0), f2(0, 1), 15ull);   // red
    OP(BindProgram, (uint64_t)PROGRAM, 3ull);
    OP(BindVertexAttribState, 1ull, (uint64_t)((uint32_t)NVN_FORMAT_RG32F << 21 | 1u << 6));
    OP(BindVertexStreamState, 1ull, 8ull);
    OP(BindVertexBuffer, 0ull, VP_VTX, (uint64_t)sizeof quad);
    OP(BindUniformBuffer, 1ull, 0ull, A + 0x2000, 32ull);   // green
    OP(DrawArrays, 5ull, 0ull, 4ull);                       // a strip
    OP(Barrier, 0ull);
    OP(CopyTextureToBuffer, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), READBACK, 0ull);
    submit_present(c, 1);
    uint64_t frames = 1;
    rec(c, 11, &frames, 8, NULL, 0);
}

// The replay reads the mode from its device record. Change it in the stream before the first draw.
static void viewport_minus_w(Cap *c) {
    int32_t dev[3] = {0, NVN_DEPTH_MODE_NEAR_IS_MINUS_W, NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT};
    rec(c, 14, dev, sizeof dev, NULL, 0);
    viewport_frames(c);
}

static int write_shader(const char *dir, uint8_t key_byte, const uint32_t *spv, size_t n, const char *json) {
    char key[65], path[1200];
    for (int i = 0; i < 32; i++) snprintf(key + 2 * i, 3, "%02x", key_byte);
    snprintf(path, sizeof path, "%s/%s.spv", dir, key);
    int ok = plat_file_write(path, spv, n * 4);
    snprintf(path, sizeof path, "%s/%s.json", dir, key);
    return ok && plat_file_write(path, json, strlen(json));
}

int st_vk_view_capture(const char *path, const char *dir, int copy) {
    return write_shader(dir, 0xa1, VS_SPV, sizeof VS_SPV / 4, VS_JSON) &&
           write_shader(dir, 0xb2, FS_SPV, sizeof FS_SPV / 4, FS_JSON) &&
           write_shader(dir, 0xc3, FS_SPV, sizeof FS_SPV / 4, FS1_JSON) &&
           write_shader(dir, 0xd4, FS_SPV, sizeof FS_SPV / 4, FS_JSON) &&
           write_capture_with(path, copy ? view_frames_copy : view_frames_off);
}

static uint32_t pixel(const uint8_t *img, int x, int y) {
    uint32_t p;
    memcpy(&p, img + (uint64_t)y * 256 + (uint64_t)x * 4, 4);
    return p;
}

// The block-linear order: packing then unpacking a level gives the same rows back (both GOB orders, a 3D level).
static void t_vk_swizzle(Cpu *c) {
    (void)c;
    const VkSwz cases[] = {
        {37, 21, 3, 4, 1, 1, 0}, {37, 21, 3, 4, 1, 1, 1},
        {560, 959, 1, 4, 4, 0, 0}, {624, 1023, 1, 1, 4, 0, 0},
        {128, 132, 3, 4, 4, 1, 0}, {128, 132, 3, 4, 4, 1, 1}, {64, 4, 1, 1, 0, 0, 0},
    };
    for (size_t k = 0; k < sizeof cases / sizeof *cases; k++) {
        VkSwz s = cases[k];
        uint64_t row = (uint64_t)s.w * s.bpb, img = row * s.h, n = img * s.d, st = vk_swz_level_bytes(&s);
        uint8_t *a = malloc(n), *b = calloc(1, n), *m = calloc(1, st);
        for (uint64_t i = 0; i < n; i++) a[i] = (uint8_t)(i * 131 + (i >> 8));
        vk_swz_pack(&s, m, st, a, row, img);
        vk_swz_unpack(&s, m, st, b, row, img);
        CHECK(!memcmp(a, b, n));
        // A pitched destination leaves the gap between rows and the gap between slices untouched.
        uint64_t pitch = row + 17, slice = pitch * s.h + 7;
        uint8_t *padded = calloc(s.d, slice);
        vk_swz_unpack(&s, m, st, padded, pitch, slice);
        for (uint32_t z = 0; z < s.d; z++) {
            for (uint32_t y = 0; y < s.h; y++) {
                uint8_t *p = padded + z * slice + y * pitch;
                CHECK(!memcmp(a + z * img + y * row, p, row));
                CHECK_EQ(p[row], 0);
            }
            CHECK_EQ(padded[(z + 1) * slice - 1], 0);
        }
        free(padded);
        // The last two pieces of the first GOB row lie past this cut, while the first two fit.
        memset(b, 0xff, n);
        vk_swz_unpack(&s, m, 256, b, row, img);
        CHECK(!memcmp(a, b, 32));
        uint8_t zero[32] = {0};
        CHECK(!memcmp(b + 32, zero, sizeof zero));
        free(a), free(b), free(m);
    }
}

// The performance monitor's VRAM line and footer, read as a run reads them, from the device just made (the PC's GPU,
// never a console number): the budget the driver gives of the device-local heaps is above 64 MiB and at most their
// size (the Vulkan specification's bound on heapBudget), this process's use at most that size; the device's name and
// driver are told. doc: docs/dev/reference/perf-monitor.md#the-sources
static void perf_figures_check(void) {
    uint64_t used = 0, budget = 0, local = 0;
    for (uint32_t i = 0; i < g_vk.memp.memoryHeapCount; i++)
        if (g_vk.memp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) local += g_vk.memp.memoryHeaps[i].size;
    int told = ma_gpu_memory(&used, &budget);
    CHECK_EQ(told, g_vk.caps.memory_budget ? 1 : 0);   // told exactly when the driver has VK_EXT_memory_budget
    if (told) CHECK(budget >= (64ull << 20) && budget <= local && used <= local);
    char name[160], driver[64];
    vk_ctx_device_text(name, sizeof name, driver, sizeof driver);
    CHECK(name[0] && driver[0]);
    rt_log("selftest: gfx-vk-replay: the monitor's VRAM %.3f of %.3f GiB (device-local heaps %.3f GiB), GPU \"%s\", "
           "driver \"%s\"", used / 1073741824.0, budget / 1073741824.0, local / 1073741824.0, name, driver);
}

static void replay_shift(void *ctx) {
    unsigned *bits = ctx;
    *bits <<= 1;
}

static void replay_set(void *ctx) {
    unsigned *bits = ctx;
    *bits |= 1;
}

// The presenter must drain every completed image before shutdown. The two intervals split the old
// observation time, with each number rounded independently to the nearest microsecond.
// doc: docs/dev/reference/vk-present.md#frame-statistics
static void check_picture_times(void) {
    char path[1300], line[1024];
    snprintf(path, sizeof path, "%.*s-vk-frames.tsv", (int)strlen(log_path()) - 4, log_path());
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    if (!f) return;
    CHECK(fgets(line, sizeof line, f) && strstr(line, "\tqueued_to_ready_ms\tready_to_observed_ms"));
    unsigned frame = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned id;
        double total, record, wait, ready, observed;
        char *tail = strrchr(line, '\t');
        if (tail) *tail++ = 0;
        char *split = strrchr(line, '\t');
        int parsed = tail && split &&
                     sscanf(line, "%u %*s %lf %*s %*s %*s %*s %*s %*s %lf %lf", &id, &total, &record, &wait) == 4 &&
                     sscanf(split, "%lf", &ready) == 1 && sscanf(tail, "%lf", &observed) == 1;
        CHECK(parsed);
        if (!parsed) break;
        frame++;
        CHECK_EQ(id, frame);
        // The short replay must not subtract a preceding run's totals and wrap the nanosecond counters.
        CHECK(record >= 0 && wait >= 0 && record < 60000 && wait < 60000);
        double error = total - ready - observed;
        CHECK(ready >= 0 && observed >= 0 && error > -0.002 && error < 0.002);
    }
    CHECK_EQ(frame, 3);
    fclose(f);
}

static void t_vk_replay(Cpu *c) {
    (void)c;
    char why[512], dir[1000], path[1100], shots[1100];
    int devices = vk_backend_list_devices(why, sizeof why);
    if (devices <= 0) {
        rt_say("selftest: gfx-vk-replay skipped: no usable Vulkan device on this PC (%s)", devices < 0 ? why : "none");
        return;
    }
    CHECK(st_folder("vk", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    CHECK(write_shader(dir, 0xa1, VS_SPV, sizeof VS_SPV / 4, VS_JSON));
    CHECK(write_shader(dir, 0xb2, FS_SPV, sizeof FS_SPV / 4, FS_JSON));
    CHECK(write_shader(dir, 0xc3, FS_SPV, sizeof FS_SPV / 4, FS1_JSON));
    // Move the fragment uniform block's two Offset decorations to the texture table at 0x20 in driver bank 2.
    uint32_t words[sizeof FS_SPV / 4];
    memcpy(words, FS_SPV, sizeof words);
    for (size_t i = 5; i < sizeof words / 4; i += words[i] >> 16)
        if (words[i] == (5u << 16 | 72u) && words[i + 3] == 35) words[i + 4] += 0x20;
    CHECK(write_shader(dir, 0xe5, words, sizeof words / 4,
                       "{\"format\":1,\"stage\":\"fragment\",\"bindings\":["
                       "{\"binding\":0,\"kind\":\"uniform_bank\",\"bank\":2,\"fixed_bytes\":[32,48]},"
                       "{\"binding\":1,\"kind\":\"texture\",\"type\":\"sampler2D\",\"handle\":{\"bank\":2,\"byte\":0}}],"
                       "\"state\":{\"targets_mask\":\"0xf\"}}"));
    snprintf(path, sizeof path, "%s/synthetic.nvncap", dir);
    CHECK(write_capture_with(path, bank_frames));
    gfx_host_set(replay_host());
    VkConfig cfg = {cfg_bool("vk-validation"), (int)cfg_int("vk-device"), 0, 0, dir, dir, 0, dir, "1", dir,
                    "synthetic", ".", NULL, 0};
    cfg.pools = cfg_str("vk-pools");
    const GfxBackend *be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (!be) {
        rt_say("selftest: gfx-vk-replay: the Vulkan back end could not be made: %s", why);
        gfx_host_set(NULL);
        return;
    }
    perf_figures_check();   // while the device is up (the replay's end takes it down)
    // Posted work and a synchronous caller share FIFO order without advancing the GPU timeline.
    uint64_t fence = vk_sync_fence();
    unsigned bits = 0;
    for (unsigned i = 0; i < 8; i++) {
        vk_sync_post(replay_shift, &bits);
        vk_sync_on_replay(replay_set, &bits);
        CHECK_EQ(bits, (2u << i) - 1);
    }
    CHECK_EQ(vk_sync_fence(), fence);
    CHECK(!vk_sync_wait(fence + 1, 0));
    ReplayOptions o = {0, 0};
    ReplayStats st;
    uint64_t validation_before = vk_backend_validation_count();
    CHECK_EQ(replay_run(path, be, &o, &st, why, sizeof why), 0);
    CHECK_EQ(st.frames, 3);
    CHECK_EQ(st.submits, 9);
    check_picture_times();
    const GfxHost *h = replay_host();
    uint64_t avail;
    const uint8_t *banks = h->gpu_to_host(BANK_READBACK, &avail);
    CHECK(banks && avail >= 64 * 256);
    if (banks && avail >= 64 * 256) {
        CHECK_EQ(pixel(banks, 18, 40), 0x000000ffu);
        CHECK_EQ(pixel(banks, 23, 40), 0x000000ffu);
        CHECK_EQ(pixel(banks, 28, 40), 0x00ff0000u);
    }
    const uint8_t *img = h->gpu_to_host(READBACK, &avail);
    CHECK(img && avail >= 64 * 256);
    if (img) {
        // The upper-left origin (the capture's DEVICE record): NDC y = +1 is the first memory row, so the quad at
        // y 0..1 fills rows 0..31 and the strip at y -1..0 rows 32..63 (vk-backend.md#window-origin).
        CHECK_EQ(pixel(img, 8, 40), 0xff00ff00u);    // green (RGBA8 little endian: A B G R)
        CHECK_EQ(pixel(img, 24, 40), 0xff0000ffu);   // red: the clear
        CHECK_EQ(pixel(img, 48, 16), 0xffff0000u);   // blue: the quad
        CHECK_EQ(pixel(img, 48, 48), 0xff204080u);   // the texture's colour
        CHECK_EQ(pixel(img, 63, 0), 0xffff0000u);
        CHECK_EQ(pixel(img, 63, 63), 0xff204080u);
        CHECK_EQ(pixel(img, 0, 0), 0xff00ff00u);
    }
    const uint8_t *img2 = h->gpu_to_host(READBACK2, &avail), *img3 = h->gpu_to_host(READBACK3, &avail);
    const uint8_t *resumed = h->gpu_to_host(READBACK3 + 0x4000, &avail);
    CHECK(resumed && avail >= 64 * 256);
    if (resumed && avail >= 64 * 256) CHECK_EQ(pixel(resumed, 8, 40), 0xff00ffffu);
    const uint8_t *packed = h->gpu_to_host(BLIT_READBACK, &avail);
    CHECK(packed && avail >= 64 * 64 * 4);
    if (packed && avail >= 64 * 64 * 4) {
        CHECK_EQ(pixel(packed, 24, 40), 15u << 6);         // red 1.0 in R11
        CHECK_EQ(pixel(packed, 8, 40), 15u << (6 + 11));  // green 1.0 in G11
        CHECK_EQ(pixel(packed, 48, 16), 15u << (5 + 22)); // blue 1.0 in B10
        // sRGB 128,64,32 decodes to about 0.216,0.0513,0.0144. Allow sampler and float packing rounding.
        uint32_t rgb = pixel(packed, 48, 48), red = rgb & 2047, green = (rgb >> 11) & 2047, blue = rgb >> 22;
        CHECK(red >= 813 && red <= 817);
        CHECK(green >= 679 && green <= 683);
        CHECK(blue >= 281 && blue <= 285);
    }
    const uint8_t *flipped = h->gpu_to_host(BLIT_READBACK + 0x8000, &avail);
    CHECK(flipped && avail >= 64 * 64 * 4);
    if (flipped && avail >= 64 * 64 * 4) {
        CHECK_EQ(pixel(flipped, 22, 32), 15u << (5 + 22)); // blue, from the top right
        CHECK_EQ(pixel(flipped, 44, 12), 15u << (6 + 11)); // green, from the bottom left
        CHECK_EQ(pixel(flipped, 36, 25), 15u << 6);        // red
        CHECK_EQ(pixel(flipped, 15, 20), 15u << (6 + 11)); // outside the copy
        CHECK_EQ(pixel(flipped, 48, 16), 15u << (5 + 22));
    }
    const uint8_t *restored = h->gpu_to_host(BLIT_READBACK + 0x4000, &avail);
    CHECK(restored && avail >= 64 * 64 * 4);
    if (restored && avail >= 64 * 64 * 4) {
        CHECK_EQ(pixel(restored, 24, 40), 0xff00ff00u);
        CHECK_EQ(pixel(restored, 23, 40), 0xff0000ffu);
        CHECK_EQ(pixel(restored, 48, 48), 0xff204080u);
    }
    CHECK(img2 && img3);
    if (img2 && img3) {
        CHECK_EQ(pixel(img2, 8, 40), 0xff00ff00u);    // green
        CHECK_EQ(pixel(img2, 48, 16), 0xffffffffu);   // white: the uniform block the GPU copied before the draw
        CHECK_EQ(pixel(img2, 48, 48), 0xff204080u);   // the strip drawn indirectly (red if it was not)
        CHECK_EQ(pixel(img3, 8, 40), 0xff00ffffu);    // yellow: the CPU's rewrite between the frames
        CHECK_EQ(pixel(img3, 48, 16), 0xffff00ffu);   // magenta: the GPU's copy of the rewritten source
        CHECK_EQ(pixel(img3, 48, 48), 0x71717171u);   // texels already in the lazy pool's backing storage
        CHECK_EQ(pixel(img2, 24, 40), 0xffffff00u);   // cyan: bank 1, the shader's own constants (black if not bound)
        CHECK_EQ(pixel(img2, 20, 40), 0xffffff00u);
        CHECK_EQ(pixel(img3, 24, 40), 0xffffff00u);
        CHECK_EQ(pixel(img2, 24, 8), 0xff0000ffu);    // red above it: the clear
    }
    int mode;
    uint64_t mirrors, copied, back;
    vk_pool_counts(&mode, &mirrors, &copied, &back);
    rt_log("selftest: gfx-vk-replay: pools %s, %llu mirrors made, %llu bytes copied into mirrors or copies, %llu "
           "written back", mode == 1 ? "mirrored" : mode == 2 ? "copied" : "read in place", (unsigned long long)mirrors,
           (unsigned long long)copied, (unsigned long long)back);
    if (mode == 1) CHECK(mirrors > 0 && copied > 0);
    if (mode == 2) CHECK(copied > 0 && back > 0);   // the CPU's writes went up, the GPU's came back
    const uint8_t *rep = h->gpu_to_host(A + 0x3000, &avail);
    uint32_t value = 0, event = 0;
    uint64_t stamp = 0;
    if (rep) memcpy(&value, rep, 4), memcpy(&stamp, rep + 0x18, 8), memcpy(&event, rep + 0x20, 4);
    CHECK_EQ(value, 0xC0FFEE);
    CHECK(stamp != 0);
    CHECK_EQ(event, 77);
    snprintf(shots, sizeof shots, "%s/synthetic-f00001.png", dir);
    CHECK(plat_file_exists(shots));
    if (cfg.validation) CHECK_EQ(vk_backend_validation_count() - validation_before, 0);
    gfx_host_set(NULL);
}


// Pool memory obtained the game's way and imported: alias pages that MapPhysicalMemory only marks (committed on first
// touch) made into a pool by the front end, which commits them first (nvn-objects.md#pool-memory-is-resident); the
// GPU's write lands in the game's memory, and afterwards the driver still makes host-visible allocations (NVIDIA
// 621.47 refuses every one after an import of uncommitted pages: docs/dev/symptoms.md). Then the end of a run started
// on the back end's own replay thread returns instead of waiting for itself, and the real end afterwards tears down.
// doc: docs/dev/reference/vk-memory.md#pools
void nvn_h_nvnMemoryPoolInitialize(Cpu *c);
void nvn_h_nvnMemoryPoolFinalize(Cpu *c);

typedef struct { VkSpan s; uint32_t value; } FillCtx;
#ifdef _WIN32
// The allocation bases of the committed host pages on both sides of an address (0: not committed).
typedef struct { uint64_t seam, before, after; } SeamBases;
static int seam_bases(void *ctx, const PlatMemRegion *r) {
    SeamBases *b = ctx;
    if (r->base < b->seam && b->seam - r->base <= r->size) b->before = r->alloc_base;
    if (r->base <= b->seam && b->seam - r->base < r->size) b->after = r->alloc_base;
    return r->base <= b->seam;
}
#endif
static void fill_on_replay(void *arg) {
    const FillCtx *f = arg;
    VkCommandBuffer cb = vk_sync_one_shot_begin();
    vkCmdFillBuffer(cb, f->s.buf, f->s.off, 256, f->value);
    vk_sync_one_shot_end(cb);
}
static void finish_on_replay(void *arg) { ((const GfxBackend *)arg)->finish(); }

static void t_vk_import(Cpu *c) {
    char why[512], dir[1000];
    int devices = vk_backend_list_devices(why, sizeof why);
    if (devices <= 0) {
        rt_say("selftest: gfx-vk-import skipped: no usable Vulkan device on this PC (%s)", devices < 0 ? why : "none");
        return;
    }
    CHECK(st_folder("vk", dir, sizeof dir));
    VkConfig cfg = {cfg_bool("vk-validation"), (int)cfg_int("vk-device"), 0, 0, dir, dir, 0, dir, "", dir,
                    "import", ".", NULL, 0};
    const GfxBackend *be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (!be) return;
    const GfxBackend *before = gfx_backend_if_set();
    gfx_backend_set(be);
    uint64_t validation_before = vk_backend_validation_count();
    MemRange al = mem_region("alias");
    // The pool straddles a boundary of the host's reservation pieces: with --vk-pool-run-break 1 (Windows) one import
    // spans two reservations, and one fill writes both sides of it (memory.md#bounded-reservations).
    uint64_t n = 16ull << 20, seam = al.base + al.size - (256ull << 20), a = seam - n / 2;
    CHECK_EQ((seam - al.base) % MEM_RUN_BREAK_PIECE, 0);   // a piece's first byte
    CHECK_EQ(mem_map_physical(a, n), 0);   // marked mapped; no page committed yet
    uint8_t *obj = (uint8_t *)(uintptr_t)st_alloc(0x100), b[0x40] = {0};
    uint32_t flags = NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    memcpy(b + 4, &flags, 4), memcpy(b + 0x10, &a, 8), memcpy(b + 0x18, &n, 8);
    c->x[0] = (uint64_t)(uintptr_t)obj, c->x[1] = (uint64_t)(uintptr_t)b;
    nvn_h_nvnMemoryPoolInitialize(c);
    CHECK_EQ(c->x[0], 1);
#ifdef _WIN32
    SeamBases sb = {seam, 0, 0};   // the pool is committed now: two reservations with the option, one without
    plat_mem_walk(seam_bases, &sb, 0);
    CHECK(sb.before && sb.after);
    if (cfg_bool("vk-pool-run-break")) CHECK(sb.before != sb.after);
    else CHECK_EQ(sb.before, sb.after);
#endif
    VkSpan s = {0};
    CHECK(vk_pool_span(seam - 128, 256, &s));
    if (s.buf) {
        FillCtx f = {s, 0x5A5A1234u};
        vk_sync_on_replay(fill_on_replay, &f);
        CHECK_EQ(*(volatile uint32_t *)(uintptr_t)(seam - 128), 0x5A5A1234u);
        CHECK_EQ(*(volatile uint32_t *)(uintptr_t)(seam + 124), 0x5A5A1234u);   // same import, next reservation
    }
    VkBuf big;   // an allocation of its own (16 MiB), not carved from a block made before the import
    int ok = vk_buf_make(&big, 16u << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "after an import");
    CHECK(ok);
    if (ok) vk_buf_free(&big);
    vk_sync_on_replay(finish_on_replay, (void *)be);   // returns: it does not wait for the thread it runs on
    c->x[0] = (uint64_t)(uintptr_t)obj;
    nvn_h_nvnMemoryPoolFinalize(c);
    be->finish();
    if (cfg.validation) CHECK_EQ(vk_backend_validation_count() - validation_before, 0);
    CHECK_EQ(mem_unmap_physical(a, n), 0);
    gfx_backend_set(before);
}

// A back end made over a fresh folder `selftest-<name>`, its pipeline cache file deleted (only this run may write it),
// the synthetic capture replayed with the replay's own end held back: the back end is still running, with pipelines
// made. NULL when it could not be made (the reason checked and logged).
static void held_finish(void) {}
static const GfxBackend *made_over(const char *name, VkConfig *cfg, void (*on_close)(void), char *dir, size_t dcap,
                                   char *cache, size_t ccap) {
    char why[512], path[1100];
    CHECK(st_folder(name, dir, dcap));
    CHECK(plat_mkdir_p(dir));
    CHECK(write_shader(dir, 0xa1, VS_SPV, sizeof VS_SPV / 4, VS_JSON));
    CHECK(write_shader(dir, 0xb2, FS_SPV, sizeof FS_SPV / 4, FS_JSON));
    CHECK(write_shader(dir, 0xc3, FS_SPV, sizeof FS_SPV / 4, FS1_JSON));
    snprintf(path, sizeof path, "%s/synthetic.nvncap", dir);
    CHECK(write_capture(path));
    gfx_host_set(replay_host());
    *cfg = (VkConfig){cfg_bool("vk-validation"), (int)cfg_int("vk-device"), 0, 0, dir, dir, 0, dir, "", dir, name, ".",
                      on_close, 0};
    cfg->pools = cfg_str("vk-pools");
    const GfxBackend *be = vk_backend_make(cfg, why, sizeof why);
    CHECK(be != NULL);
    if (!be) {
        rt_say("selftest: %s: the Vulkan back end could not be made: %s", name, why);
        gfx_host_set(NULL);
        return NULL;
    }
    snprintf(cache, ccap, "%s", vk_pipe_cache_path());
    plat_file_delete(cache);
    return be;
}

static void replay_held(const GfxBackend *be, const char *dir) {
    char why[512], path[1100];
    snprintf(path, sizeof path, "%s/synthetic.nvncap", dir);
    uint64_t made0, made, failed, ns, max_ns, loaded;
    vk_pipe_stats(&made0, &failed, &ns, &max_ns, &loaded);
    GfxBackend held = *be;
    held.finish = held_finish;
    ReplayOptions o = {0, 0};
    ReplayStats st;
    CHECK_EQ(replay_run(path, &held, &o, &st, why, sizeof why), 0);
    vk_pipe_stats(&made, &failed, &ns, &max_ns, &loaded);
    CHECK(made > made0);
}

static const GfxBackend *replayed(const char *name, VkConfig *cfg, void (*on_close)(void), char *dir, size_t dcap,
                                  char *cache, size_t ccap) {
    const GfxBackend *be = made_over(name, cfg, on_close, dir, dcap, cache, ccap);
    if (be) replay_held(be, dir);
    return be;
}

int st_vk_skipped(const char *test) {
    char why[512];
    int devices = vk_backend_list_devices(why, sizeof why);
    if (devices > 0) return 0;
    rt_say("selftest: %s skipped: no usable Vulkan device on this PC (%s)", test, devices < 0 ? why : "none");
    return 1;
}

// The window closed: the present thread sees it and the run must end in full on a thread that is not the back end's,
// so that the pipeline cache is written (it ended on vk-present and returned before writing it: docs/dev/symptoms.md).
// After the replay the close is asked of the present thread. Afterwards the cache file exists, and the driver takes it
// when the back end is made again. doc: docs/dev/reference/vk-backend.md#the-end-of-a-run
static const GfxBackend *g_close_be;
static int g_closed;
static const char *g_closed_on;
static void closed(void) {   // the game's on_close ends the process; this one ends the back end and says so
    g_closed_on = vk_sync_own_thread();
    g_close_be->finish();
    __atomic_store_n(&g_closed, 1, __ATOMIC_RELEASE);
}

static void t_vk_window_closed(Cpu *c) {
    (void)c;
    char why[512], dir[1000], cache[1300];
    if (st_vk_skipped("gfx-vk-window-closed")) return;
    VkConfig cfg;
    g_closed = 0, g_closed_on = NULL;
    const GfxBackend *be = g_close_be = replayed("vk-close", &cfg, closed, dir, sizeof dir, cache, sizeof cache);
    if (!be) return;
    vk_present_close();
    uint64_t end = plat_now_ns() + 30000000000ull;
    while (!__atomic_load_n(&g_closed, __ATOMIC_ACQUIRE) && plat_now_ns() < end) plat_sleep_ns(1000000);
    CHECK(__atomic_load_n(&g_closed, __ATOMIC_ACQUIRE));
    if (!__atomic_load_n(&g_closed, __ATOMIC_ACQUIRE)) {   // the close was not seen: end the back end here
        be->finish();
        gfx_host_set(NULL);
        return;
    }
    CHECK(g_closed_on == NULL);   // the end ran on a thread of its own, not on vk-present
    uint64_t n = 0;
    uint8_t *data = plat_file_read(cache, &n);
    CHECK(data && n > 0);
    free(data);
    cfg.on_close = NULL;   // the next start reads the file: the driver must take it
    be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (be) {
        uint64_t made, failed, ns, max_ns, loaded;
        vk_pipe_stats(&made, &failed, &ns, &max_ns, &loaded);
        CHECK_EQ(loaded, n);
        // During preparation the app still owns shutdown. No guest thread or save has started.
        CHECK(vk_backend_prepare_window(1));
        vk_present_close();
        end = plat_now_ns() + 5000000000ull;
        while (vk_present_window_open() && plat_now_ns() < end) plat_sleep_ns(1000000);
        CHECK(!vk_backend_prepare_window(0));
        be->finish();
    }
    gfx_host_set(NULL);
}

// The cache saved during the run (--vk-cache-autosave 1, the quiet time made 100 ms): after the replay made pipelines
// the saver writes the file while the back end still runs, once; with nothing new made it does not write again.
// doc: docs/dev/reference/vk-pipelines.md#saved-during-the-run
static void t_vk_cache_autosave(Cpu *c) {
    (void)c;
    char dir[1000], cache[1300];
    if (st_vk_skipped("gfx-vk-cache-autosave")) return;
    if (!cfg_bool("vk-cache-autosave")) {
        rt_say("selftest: gfx-vk-cache-autosave skipped: --vk-cache-autosave 0");
        return;
    }
    vk_pipe_saver_quiet(100000000ull);
    VkConfig cfg;
    const GfxBackend *be = replayed("vk-autosave", &cfg, NULL, dir, sizeof dir, cache, sizeof cache);
    if (be) {
        uint64_t end = plat_now_ns() + 10000000000ull;
        while (!vk_pipe_saves() && plat_now_ns() < end) plat_sleep_ns(1000000);
        CHECK_EQ(vk_pipe_saves(), 1);
        uint64_t n = 0;
        uint8_t *data = plat_file_read(cache, &n);
        CHECK(data && n > 0);   // written before the end of the run
        free(data);
        plat_sleep_ns(1500000000ull);   // three of the saver's rounds with nothing new
        CHECK_EQ(vk_pipe_saves(), 1);
        CHECK(vk_pipe_cache_misses() > 0);   // the empty cache held none of them
        vk_pipe_cache_test_add();       // a miss the cache's bytes do not show: compared, not written again
        plat_sleep_ns(1500000000ull);
        CHECK_EQ(vk_pipe_saves(), 1);
        CHECK(!vk_pipe_cache_must_write(64, 64, 7, 7));
        CHECK(vk_pipe_cache_must_write(64, 64, 7, 8));   // other bytes of the same size (AMD) are written
        CHECK(vk_pipe_cache_must_write(65, 64, 7, 7));
        be->finish();
        gfx_host_set(NULL);
    }
    vk_pipe_saver_quiet(5000000000ull);
}

// A texture view stays where it is when later view ids are described: the replay thread keeps pointers to an open
// pass's attachment views while guest threads describe new ids (one array grown by realloc moved them, and a draw read
// a freed view: docs/dev/symptoms.md). doc: docs/dev/reference/vk-backend.md#textures
static void t_vk_view_ids(Cpu *c) {
    (void)c;
    char dir[1000], cache[1300];
    if (st_vk_skipped("gfx-vk-view-ids")) return;
    VkConfig cfg;
    const GfxBackend *be = replayed("vk-view-ids", &cfg, NULL, dir, sizeof dir, cache, sizeof cache);
    if (!be) return;
    const VkTexView *before = vk_tex_view(RT_VIEW, "target", "selftest");
    CHECK(before != NULL);
    // The same colour handle can occur in both branches of a shader. Keep its ordinary view.
    const VkTexView *colour = vk_tex_view(RT_VIEW, "sampler2DArray", "selftest");
    CHECK(colour && !colour->depth);
    CHECK(!vk_tex_view(RT_VIEW, "sampler2DArrayShadow", "selftest"));
    CHECK(vk_tex_view(RT_VIEW, "sampler2DArray", "selftest") == colour);
    const VkTexView *shadow = vk_tex_dummy("sampler2DArrayShadow");
    CHECK(shadow->view && shadow->depth && shadow->aspect == VK_IMAGE_ASPECT_DEPTH_BIT);
    CHECK_EQ(shadow->format, VK_FORMAT_D16_UNORM);
    CHECK(vk_tex_dummy("sampler2DArrayShadow") == shadow);
    CHECK(vk_tex_dummy("sampler2DArray")->image != shadow->image);
    const VkTexView *cube = vk_tex_dummy("samplerCubeShadow");
    CHECK(cube->image == shadow->image && cube->view != shadow->view && cube->layers == 6);
    NvnTexView none = {0};
    for (uint32_t id = 3; id < (1u << 20); id = id * 2 + 1) vk_tex_note_view(id, &none);   // the table grown 10 times
    CHECK(vk_tex_view(RT_VIEW, "target", "selftest") == before);
    CHECK(vk_tex_view((1u << 21) + 5, "target", "selftest") == NULL);   // never described
    be->finish();
    gfx_host_set(NULL);
}

static void rehash(VkKeyRec *r) {   // the record's FNV-1a, as vk_pipe_keys.c writes it
    const uint8_t *p = (const uint8_t *)r;
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < offsetof(VkKeyRec, hash); i++) h = (h ^ p[i]) * 0x100000001b3ull;
    r->hash = h ? h : 1;
}

// Pipelines made ahead of their draws from the key list and the shipped list: a first back end replays the capture and
// writes the key list; a second one over the same folder, its pipeline cache deleted, its key list without the last
// record and with one record whose shader has no files and one with a sample count no device has, and a shipped list
// with that last record, the first one (which the key list holds too) and another record whose shader has no files,
// makes the union's pipelines on its prewarm threads before any draw, skipping the three records it cannot make; then
// the capture's draws take those pipelines (none made on the replay thread) and draw the same picture, and the key list
// written at the end does not take the record only the shipped list holds.
// doc: docs/dev/reference/vk-pipelines.md#made-ahead
static void t_vk_prewarm(Cpu *c) {
    (void)c;
    char dir[1000], cache[1300], keys[1300], why[512], path[1100];
    if (st_vk_skipped("gfx-vk-prewarm")) return;
    if (!cfg_bool("vk-prewarm")) {
        rt_say("selftest: gfx-vk-prewarm skipped: --vk-prewarm 0");
        return;
    }
    VkConfig cfg;
    const GfxBackend *be = replayed("vk-prewarm", &cfg, NULL, dir, sizeof dir, cache, sizeof cache);
    if (!be) return;
    snprintf(keys, sizeof keys, "%s", cache);   // beside the cache, named by the device (known before the finish)
    char *slash = strrchr(keys, '/');
    if (slash)
        snprintf(slash + 1, sizeof keys - (size_t)(slash + 1 - keys), "vk-pipeline-keys-%04x-%04x.bin",
                 g_vk.props.vendorID, g_vk.props.deviceID);
    be->finish();   // the list written
    gfx_host_set(NULL);
    uint64_t size = 0, bad = 0;
    uint8_t *data = plat_file_read(keys, &size);
    VkKeyRec *rec = NULL;
    size_t n = 0;
    CHECK(data && vk_keys_parse(data, (size_t)size, &rec, &n, &bad, why, sizeof why));
    free(data);
    CHECK(n >= 2);
    if (n < 2) return free(rec);
    VkKeyRec *more = realloc(rec, (n + 2) * sizeof *rec);
    CHECK(more != NULL);
    if (!more) return free(rec);
    rec = more;
    VkKeyRec last = rec[n - 1];   // the shipped list's alone
    rec[n - 1] = rec[0], memset(rec[n - 1].key[0], 0xdd, 32), rehash(&rec[n - 1]);   // no files with that key
    rec[n] = rec[0], rec[n].state.samples = 64, rehash(&rec[n]);   // no device has 64 samples
    size_t bytes = 0;
    uint8_t *file = vk_keys_bytes(rec, n + 1, &bytes);
    CHECK(file && plat_file_replace(keys, file, bytes));
    free(file);
    // the shipped list: the last record, the first (also in the key list), one more whose shader has no files
    VkKeyRec ship[3] = {last, rec[0], rec[0]};
    memset(ship[2].key[1], 0xee, 32), rehash(&ship[2]);
    char states[1100], text[4096] = "# the self-test's own\nmtf-pipeline-states 1\n";
    snprintf(states, sizeof states, "%s", cfg_str("vk-pipeline-states"));
    for (int i = 0; i < 3; i++) {
        size_t at = strlen(text), len = vk_states_line(&ship[i], text + at, sizeof text - at - 2);
        CHECK(len > 0);
        text[at + len] = '\n', text[at + len + 1] = 0;
    }
    char folder[1100];
    snprintf(folder, sizeof folder, "%s", states);
    char *cut = strrchr(folder, '/');
    if (cut) *cut = 0;
    CHECK(plat_mkdir_p(folder) && plat_file_replace(states, text, strlen(text)));
    free(rec);
    plat_file_delete(cache);
    gfx_host_set(replay_host());
    be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (!be) return gfx_host_set(NULL);
    uint64_t made, skip_shader, skip_device, failed, end = plat_now_ns() + 10000000000ull;
    VkPreparation progress;
    while (!vk_backend_prepared(&progress) && plat_now_ns() < end) plat_sleep_ns(1000000);
    CHECK(vk_backend_prepared(&progress));
    CHECK_EQ(progress.listed, n + 3);
    CHECK_EQ(progress.processed, progress.listed);
    CHECK_EQ(progress.motion_done, progress.motion_total);
    CHECK(vk_prewarm_counts(&made, &skip_shader, &skip_device, &failed));
    CHECK_EQ(made, n);
    CHECK_EQ(skip_shader, 2);
    CHECK_EQ(skip_device, 1);
    CHECK_EQ(failed, 0);
    size_t own, shipped, both;
    vk_prewarm_listed(&own, &shipped, &both);
    CHECK(own == n + 1 && shipped == 2 && both == 1);
    uint64_t r0, r1, pfailed, ns, max_ns, loaded, waits, wait_ns, wait_max, used;
    vk_pipe_stats(&r0, &pfailed, &ns, &max_ns, &loaded);
    GfxBackend held = *be;
    held.finish = held_finish;
    ReplayOptions o = {0, 0};
    ReplayStats st;
    snprintf(path, sizeof path, "%s/synthetic.nvncap", dir);
    CHECK_EQ(replay_run(path, &held, &o, &st, why, sizeof why), 0);
    vk_pipe_stats(&r1, &pfailed, &ns, &max_ns, &loaded);
    vk_pipe_ahead_stats(&waits, &wait_ns, &wait_max, &used);
    CHECK_EQ(r1 - r0, 0);   // no graphics pipeline made on the replay thread
    CHECK_EQ(used, n);
    CHECK_EQ(waits, 0);     // all made before the replay began
    uint64_t avail;
    const uint8_t *img = replay_host()->gpu_to_host(READBACK, &avail);
    CHECK(img && avail >= 64 * 256);
    if (img) {   // the picture of gfx-vk-replay
        CHECK_EQ(pixel(img, 8, 40), 0xff00ff00u);
        CHECK_EQ(pixel(img, 24, 40), 0xff0000ffu);
        CHECK_EQ(pixel(img, 48, 16), 0xffff0000u);
        CHECK_EQ(pixel(img, 48, 48), 0xff204080u);
    }
    be->finish();
    gfx_host_set(NULL);
    plat_file_delete(states);   // the other tests' back ends read no shipped list
    data = plat_file_read(keys, &size);   // this PC's list: its own records, not the one only the shipped list held
    CHECK(data && vk_keys_parse(data, (size_t)size, &rec, &n, &bad, why, sizeof why) && n == own);
    for (size_t i = 0; rec && i < n; i++) CHECK(rec[i].hash != last.hash);
    free(data), free(rec);
}

// Translations loaded by key ahead of their first use (for pipelines made ahead of their draws), on any thread: a key with its files loads once however many threads ask at once; a wrong stage, a key with no files and a
// key that is not 64 lower-case hex digits give none. The replay's front-end shaders with those keys then take the
// loaded translation (the same module) instead of loading it again. Eight threads asking for a module's variants at
// once get one variant per change (the variant list was grown without a lock before 2026-12-08).
// doc: docs/dev/reference/vk-shaders.md#translations-and-front-end-shaders
typedef struct { const char *key; int stage; VkShader *got; } ByKey;
static void by_key_thread(void *arg) {
    ByKey *k = arg;
    k->got = vk_shader_by_key(k->key, k->stage);
}

enum { NCHANGE = 16 };
static VkSpirvChange change_n(int i) {   // integer inputs, then outputs demoted one location each
    return (VkSpirvChange){0, i < 2 ? 0 : 1u << (i - 2), i == 0, i == 1, 1};
}
typedef struct { VkShader *s; VkShaderModule m[NCHANGE]; int same; } VarCtx;
static void variant_thread(void *arg) {
    VarCtx *v = arg;
    v->same = 1;
    for (int i = 0; i < 20 * NCHANGE; i++) {
        VkSpirvChange c = change_n(i % NCHANGE);
        VkShaderModule m = vk_shader_module(v->s, &c);
        if (i < NCHANGE) v->m[i] = m;
        else v->same &= m == v->m[i % NCHANGE];
    }
}

// Reproduce an empty driver cache even on a PC with an implicit driver cache from a previous test.
static unsigned restore_calls;
static VKAPI_ATTR VkResult VKAPI_CALL cold_library(VkDevice device, VkPipelineCache cache, uint32_t count,
                                                   const VkGraphicsPipelineCreateInfo *ci,
                                                   const VkAllocationCallbacks *callbacks, VkPipeline *out) {
    (void)device, (void)cache, (void)callbacks;
    CHECK_EQ(count, 1);
    CHECK(ci->flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR);
    CHECK(ci->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
    restore_calls++;
    *out = VK_NULL_HANDLE;
    return VK_PIPELINE_COMPILE_REQUIRED;
}

// Two matching interfaces with different attachment masks must link from one pair of libraries.
// A different fixed point size must take the normal complete pipeline path on the same device.
// doc: docs/dev/reference/vk-pipelines.md#programs-from-the-game
static void link_program(VkShader *vs, VkShader *fs) {
    if (!g_vk.caps.fast_link || !cfg_bool("vk-program-libraries")) return;
    VkProgramRec program = {0};
    VkShader *st[6] = {vs, fs};
    VkGfxKey k = {.shader = {VS_ID, FS_ID}, .samples = 1, .sample_mask = 1, .depth_minus_one = 1,
                  .point_size = 1.0f, .polygon_mode = 2, .topology_class = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                  .patch_points = 3, .logic_op = 3, .color_fmt = {VK_FORMAT_R8G8B8A8_UNORM}};
    if (g_vk.caps.cache_control) {
        PFN_vkCreateGraphicsPipelines saved = vkCreateGraphicsPipelines;
        restore_calls = 0;
        vkCreateGraphicsPipelines = cold_library;
        CHECK_EQ(vk_pipe_program(&program, st, 1), 0);
        CHECK_EQ(vk_pipe_program(&program, st, 1), 0);
        vkCreateGraphicsPipelines = saved;
        CHECK_EQ(restore_calls, 2);   // one per part, no retry on a miss
        CHECK_EQ(vk_lib_count(), 0);
        k.channel_mask = 7;
        VkPipe *full = vk_pipe_graphics(&k);
        CHECK(full && full->pipe);
        CHECK_EQ(vk_lib_links(), 0);
        vk_lib_destroy();
    }
    CHECK_EQ(vk_pipe_program(&program, st, 0), 1);
    CHECK_EQ(vk_pipe_program(&program, st, g_vk.caps.cache_control), 1);
    CHECK_EQ(vk_lib_count(), 2);
    uint64_t links = vk_lib_links();
    for (int i = 0; i < 2; i++) {
        k.channel_mask = i ? 11 : 9;
        VkPipe *p = vk_pipe_graphics(&k);
        CHECK(p && p->pipe);
        CHECK_EQ(vk_lib_links(), ++links);
    }
    if (g_vk.caps.cache_control) {   // a start holds no part: the draw takes its two from the driver's cache
        vk_lib_destroy();
        CHECK(!vk_lib_usable());
        vk_lib_restore(1);
        k.channel_mask = 5;
        VkPipe *restored = vk_pipe_graphics(&k);
        CHECK(restored && restored->pipe);
        CHECK(vk_lib_links() == (vk_lib_count() == 2));   // a driver may keep nothing: then the complete pipeline
        links = vk_lib_links();
    }
    k.point_size = 2.0f;
    CHECK(!vk_lib_compatible(&k));
    VkPipe *p = vk_pipe_graphics(&k);
    CHECK(p && p->pipe);
    CHECK_EQ(vk_lib_links(), links);
}

static void t_vk_shader_by_key(Cpu *c) {
    (void)c;
    char dir[1000], cache[1300], a1[65], b2[65], dd[65], bad[65];
    if (st_vk_skipped("gfx-vk-shader-by-key")) return;
    VkConfig cfg;
    const GfxBackend *be = made_over("vk-by-key", &cfg, NULL, dir, sizeof dir, cache, sizeof cache);
    if (!be) return;
    for (int i = 0; i < 32; i++)
        snprintf(a1 + 2 * i, 3, "a1"), snprintf(b2 + 2 * i, 3, "b2"), snprintf(dd + 2 * i, 3, "dd");
    uint64_t ahead0, adopted0, ahead, adopted;
    vk_shader_stats_ahead(&ahead0, &adopted0);
    ByKey k[8];
    PlatThread *t[8];
    for (int i = 0; i < 8; i++) k[i] = (ByKey){i < 4 ? a1 : b2, i < 4 ? 0 : 1, NULL};
    for (int i = 0; i < 8; i++) t[i] = plat_thread_start(by_key_thread, &k[i], 1 << 18, "by-key");
    for (int i = 0; i < 8; i++)
        if (t[i]) plat_thread_join(t[i]);
    VkShader *vs = k[0].got, *fs = k[4].got;
    CHECK(vs && vs->module && fs && fs->module);
    for (int i = 1; i < 8; i++) CHECK(k[i].got == (i < 4 ? vs : fs));
    vk_shader_stats_ahead(&ahead, &adopted);
    CHECK_EQ(ahead - ahead0, 2);   // once each
    CHECK(vk_shader_by_key(a1, 0) == vs);
    CHECK(vk_shader_by_key(a1, 1) == NULL);   // its description says vertex
    CHECK(vk_shader_by_key(dd, 0) == NULL);   // no files
    snprintf(bad, sizeof bad, "%s", a1);
    bad[5] = 'A';
    CHECK(vk_shader_by_key(bad, 0) == NULL);
    snprintf(bad, sizeof bad, "../%s", a1 + 3);
    CHECK(vk_shader_by_key(bad, 0) == NULL);
    CHECK(vk_shader_by_key(a1 + 1, 0) == NULL);   // 63 digits
    CHECK(vk_shader_by_key(a1, 6) == NULL && vk_shader_by_key(a1, -1) == NULL && vk_shader_by_key(NULL, 0) == NULL);
    VarCtx v[8];
    for (int i = 0; i < 8; i++) v[i] = (VarCtx){vs, {0}, 0};
    for (int i = 0; i < 8; i++) t[i] = plat_thread_start(variant_thread, &v[i], 1 << 18, "variants");
    for (int i = 0; i < 8; i++)
        if (t[i]) plat_thread_join(t[i]);
    int agree = 1;
    for (int i = 0; i < 8; i++) {
        agree &= v[i].same;
        for (int j = 0; j < NCHANGE; j++) agree &= v[i].m[j] && v[i].m[j] == v[0].m[j];
    }
    CHECK(agree);
    CHECK_EQ(vs->nvar, NCHANGE);
    CHECK(v[0].m[0] != vs->module);   // an integer input: a module of its own
    replay_held(be, dir);
    vk_shader_stats_ahead(&ahead, &adopted);
    CHECK_EQ(adopted - adopted0, 2);   // the vertex and the first fragment program; the other was loaded as before
    const VkShader *fvs = vk_shader_get(VS_ID), *ffs = vk_shader_get(FS_ID), *ff1 = vk_shader_get(FS1_ID);
    CHECK(fvs && fvs->module == vs->module && fvs->tid == vs->tid && fvs->tr == vs);
    CHECK(ffs && ffs->module == fs->module && ffs->tid == fs->tid);
    CHECK(ff1 && ff1->module && ff1->tid != fs->tid && ff1->c1 != NULL);
    link_program(vs, fs);
    be->finish();
    gfx_host_set(NULL);
}

// Every block has its own constant colour. Odd sizes exercise the last partial row and column at each split.
static void t_vk_astc_upload(Cpu *c) {
    (void)c;
    enum { WIDTH = 1001, HEIGHT = 733, BW = 6, BH = 5, BLOCKS = ((WIDTH + BW - 1) / BW) * ((HEIGHT + BH - 1) / BH) };
    uint8_t *blocks = malloc(BLOCKS * 16), *expected = malloc(WIDTH * HEIGHT * 4), *result = malloc(WIDTH * HEIGHT * 4);
    CHECK(blocks && expected && result);
    if (blocks && expected && result) {
        for (int i = 0; i < BLOCKS; i++) {
            uint8_t *b = blocks + i * 16;
            memset(b, 0xff, 16);
            b[0] = 0xfc, b[1] = 0xfd;
            for (int k = 0; k < 4; k++) b[9 + 2 * k] = (uint8_t)((i >> k) + 23 * k);
        }
        for (int s = 0; s <= 1; s++) {
            astc_decode_ldr(blocks, WIDTH, HEIGHT, BW, BH, s, expected);
            memset(result, 0xcc, WIDTH * HEIGHT * 4);
            vk_astc_decode_upload(blocks, WIDTH, HEIGHT, BW, BH, s, result);
            CHECK(!memcmp(result, expected, WIDTH * HEIGHT * 4));
            vk_astc_workers_stop();   // the next backend can start its own workers
        }
    }
    free(result), free(expected), free(blocks);
}

// doc: docs/dev/reference/vk-caps.md#viewport-limits
// A viewport past the device's limits drawn by a vertex program alone (no geometry stage that fans out). With the limit
// set to 64 (--vk-viewport-max) viewport_frames' viewport is past it; the pipeline's vertex stage moves the position by
// the pushed correction, so the quad lands where the game's viewport puts it: the target's left half green, the right
// half the clear's red. With --vk-viewport-fix 0 the viewport is kept inside the limits (64 wide from x -64) and the
// quad lands left of the target: all red. That was every such draw before 2026-12-10, the dark patches on the court as
// a player runs in (docs/dev/symptoms.md).
static int viewport_case(int fix, int negative, uint32_t *left, uint32_t *right) {
    char why[512], dir[1000], path[1100];
    CHECK(st_folder(negative ? "vk-viewport-depth" : fix ? "vk-viewport-fix" : "vk-viewport-kept", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    uint32_t vs[sizeof VS_SPV / 4];
    memcpy(vs, VS_SPV, sizeof vs);
    if (negative) {
        // The fixture's float constant 21 is clip Z. A quad at -0.5 is visible only with -W..W.
        unsigned changed = 0;
        for (size_t at = 5; at < sizeof vs / 4; at += vs[at] >> 16) {
            if (vs[at] == 0x4002b && vs[at + 1] == 6 && vs[at + 2] == 21)
                vs[at + 3] = 0xbf000000u, changed++;
        }
        CHECK_EQ(changed, 1);
    }
    CHECK(write_shader(dir, 0xa1, vs, sizeof vs / 4, VS_JSON));
    CHECK(write_shader(dir, 0xb2, FS_SPV, sizeof FS_SPV / 4, FS_JSON));
    CHECK(write_shader(dir, 0xc3, FS_SPV, sizeof FS_SPV / 4, FS1_JSON));
    snprintf(path, sizeof path, "%s/viewport.nvncap", dir);
    CHECK(write_capture_with(path, negative == 1 ? viewport_minus_w : viewport_frames));
    gfx_host_set(replay_host());
    VkConfig cfg = {cfg_bool("vk-validation"), (int)cfg_int("vk-device"), 0, 0, dir, dir, 0, dir, "", dir,
                    "viewport", ".", NULL, 0};
    cfg.pools = cfg_str("vk-pools");
    const GfxBackend *be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (!be) {
        rt_say("selftest: gfx-vk-viewport-fix: the Vulkan back end could not be made: %s", why);
        gfx_host_set(NULL);
        return 0;
    }
    CHECK(g_vk.caps.limits.maxViewportDimensions[0] == 64);
    vk_viewport_fix_set(fix);
    if (negative) {
        // No prewarm workers in these cases. Exercise the same fallback even on a device with the extension.
        g_vk.caps.depth_clip_control = 0;
    }
    uint64_t validation_before = vk_backend_validation_count();
    ReplayOptions o = {0, 0};
    ReplayStats st;
    CHECK_EQ(replay_run(path, be, &o, &st, why, sizeof why), 0);
    uint64_t avail;
    const uint8_t *img = replay_host()->gpu_to_host(READBACK, &avail);
    int ok = img && avail >= 64 * 256;
    CHECK(ok);
    if (ok) *left = pixel(img, 16, 32), *right = pixel(img, 48, 32);
    if (cfg.validation) CHECK_EQ(vk_backend_validation_count() - validation_before, 0);
    gfx_host_set(NULL);
    return ok;
}

static void t_vk_viewport_fix(Cpu *c) {
    (void)c;
    if (st_vk_skipped("gfx-vk-viewport-fix")) return;
    char was[24];
    snprintf(was, sizeof was, "%lld", (long long)cfg_int("vk-viewport-max"));
    cfg_set("vk-viewport-max", "64", "self-tests");
    uint32_t left = 0, right = 0;
    if (viewport_case(1, 0, &left, &right)) {
        CHECK_EQ(left, 0xff00ff00u);    // green: the quad where the game's viewport puts it
        CHECK_EQ(right, 0xff0000ffu);   // red: the clear
    }
    if (viewport_case(0, 0, &left, &right)) {
        CHECK_EQ(left, 0xff0000ffu);    // kept inside the limits: the quad is off the target
        CHECK_EQ(right, 0xff0000ffu);
    }
    int old_clip = g_depth_minus_one, old_origin = g_lower_left;
    int prewarm = cfg_bool("vk-prewarm");
    cfg_set("vk-prewarm", "0", "self-tests");
    if (viewport_case(1, 1, &left, &right)) {
        CHECK_EQ(left, 0xff00ff00u);
        CHECK_EQ(right, 0xff0000ffu);
    }
    if (viewport_case(1, 2, &left, &right)) {
        CHECK_EQ(left, 0xff0000ffu);
        CHECK_EQ(right, 0xff0000ffu);
    }
    vk_exec_set_device_modes(old_clip, old_origin);
    cfg_set("vk-prewarm", prewarm ? "1" : "0", "self-tests");
    cfg_set("vk-viewport-max", was, "self-tests");
    vk_viewport_fix_set((int)cfg_int("vk-viewport-fix"));
}

// ---- textures given back with their pool (vk-memory.md#textures-given-back)
#define C 0x300000000ull               // pool C: GPU only, finalized after frame 2, then made again at the same address
#define REL_VIEW 6
#define REL_READ1 (A + 0xC0000)        // frame 2: the texture copied out, queued before the finalize
#define REL_READ2 (A + 0xD0000)        // frame 3: the picture of a draw sampling the view in the new pool
#define REL_READ3 (A + 0xE0000)        // frame 3: the view copied out

static void pool_c(Cap *c, uint64_t serial, int alive) {
    uint64_t q[3] = {serial, C, POOL_SIZE};
    uint32_t f[2] = {NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED, (uint32_t)alive};
    rec(c, 2, q, 24, f, 8);
}

static void release_frames(Cap *c) {
    uint64_t size;
    pool_c(c, 3, 1);
    texview(c, REL_VIEW, 64, 64, C, NVN_FORMAT_RGBA8, &size);
    g_nops = g_count = 0;   // frame 1: the GPU clears it blue: the image holds it, memory does not
    OP(ClearTexture, (uint64_t)REL_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), f2(0, 0), f2(1, 1), 15ull);
    OP(Barrier, 0ull);
    submit_present(c, 1);
    g_nops = g_count = 0;   // frame 2: a use queued before the finalize
    OP(CopyTextureToBuffer, (uint64_t)REL_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), REL_READ1, 0ull);
    submit_present(c, 2);
    pool_c(c, 3, 0);        // finalized; a new pool at the same address, with its own texels, the same view id
    pool_c(c, 4, 1);
    uint8_t *tex = malloc(size);
    memset(tex, 0x33, size);
    memory(c, C, tex, size);
    free(tex);
    NvnDescriptor td = {NVN_DESC_TEXTURE, REL_VIEW, {0}};
    memory(c, A + 0x10000 + 5 * 32, &td, sizeof td);
    g_nops = g_count = 0;   // frame 3: drawn with and copied out
    OP(SetTexturePool, A + 0x10000, 16ull);
    OP(SetSamplerPool, A + 0x11000, 16ull);
    OP(SetRenderTargets, 1ull, (uint64_t)RT_VIEW, 0ull);
    OP(SetViewport, 0ull, 0ull, 64ull, 64ull);
    OP(SetScissor, 0ull, 0ull, 64ull, 64ull);
    OP(ClearTexture, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), f2(1, 0), f2(0, 1), 15ull);
    OP(BindProgram, (uint64_t)PROGRAM, 3ull);
    OP(BindVertexAttribState, 1ull, (uint64_t)((uint32_t)NVN_FORMAT_RG32F << 21 | 1u << 6));
    OP(BindVertexStreamState, 1ull, 8ull);
    OP(BindVertexBuffer, 0ull, A, 256ull);
    OP(BindUniformBuffer, 1ull, 0ull, A + 0x2200, 32ull);   // the texture
    OP(BindTexture, 1ull, 0ull, 5ull | 3ull << 20);
    OP(DrawArrays, 5ull, 8ull, 4ull);                       // the bottom-right quarter
    OP(Barrier, 0ull);
    OP(CopyTextureToBuffer, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), REL_READ2, 0ull);
    OP(CopyTextureToBuffer, (uint64_t)REL_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), REL_READ3, 0ull);
    submit_present(c, 3);
    uint64_t frames = 3;
    rec(c, 11, &frames, 8, NULL, 0);
}

// The replay thread is held while frame 2 is queued and released when the replay waits after the finalize: the
// finalize reaches the back end while the copy that reads the texture is not recorded yet (whatever the timing).
static struct {
    const GfxBackend *in;
    int submits, blocked, go;
    PlatThread *blocker;
    uint64_t held_images, held_bytes;   // vk_tex_counts at the finalize and at the end
    uint64_t end_images, end_bytes, end_given, end_pending;
} g_rel;
static void rel_block(void *arg) {
    (void)arg;
    __atomic_store_n(&g_rel.blocked, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&g_rel.go, __ATOMIC_ACQUIRE)) plat_sleep_ns(100000);
}
static void rel_blocker(void *arg) { (void)arg, vk_sync_on_replay(rel_block, NULL); }
static void rel_submit(const GfxSubmit *s) {
    if (++g_rel.submits == 2) {
        g_rel.blocker = plat_thread_start(rel_blocker, NULL, 1 << 16, "selftest-hold");
        while (g_rel.blocker && !__atomic_load_n(&g_rel.blocked, __ATOMIC_ACQUIRE)) plat_sleep_ns(100000);
    }
    g_rel.in->submit(s);
}
static void rel_pool(const GfxPool *p, int alive) {
    if (!alive && p->serial == 3) vk_tex_counts(&g_rel.held_images, &g_rel.held_bytes);
    g_rel.in->pool(p, alive);
}
static int rel_wait(uint64_t value, uint64_t timeout_ns) {
    if (g_rel.blocker) {
        __atomic_store_n(&g_rel.go, 1, __ATOMIC_RELEASE);
        plat_thread_join(g_rel.blocker);
        g_rel.blocker = NULL;
    }
    return g_rel.in->wait(value, timeout_ns);
}
static void release_barrier(void *ctx) { (void)ctx; }
static void rel_finish(void) {   // after the replay's last wait: every job done
    uint64_t bytes;
    vk_tex_counts(&g_rel.end_images, &g_rel.end_bytes);
    vk_tex_gc_counts(&g_rel.end_given, &bytes, &g_rel.end_pending);
    if (cfg_bool("tex-release")) {
        // Finalizing after the last fence must also release the image when the game stops submitting work.
        GfxPool last = {.serial = 4, .gpu = C, .size = POOL_SIZE};
        GfxPool alias = {.serial = 5, .gpu = C, .size = POOL_SIZE};
        g_rel.in->pool(&alias, 1);
        g_rel.in->pool(&last, 0);
        vk_sync_on_replay(release_barrier, NULL);
        uint64_t freed, pending;
        vk_tex_gc_counts(&freed, &bytes, &pending);
        CHECK_EQ(freed, g_rel.end_given);   // another live range still names the same storage
        g_rel.in->pool(&alias, 0);
        vk_sync_on_replay(release_barrier, NULL);
        vk_tex_gc_counts(&freed, &bytes, &pending);
        CHECK_EQ(freed, g_rel.end_given + 1);
        CHECK_EQ(pending, 0);
    }
    g_rel.in->finish();
}

// One replay of the capture with --tex-release on (1) or off (0); the readbacks' pixel, or 0 when it did not run.
static void release_run(int on, const char *dir, uint32_t px[3], uint64_t given[3]) {
    char why[512], path[1100];
    snprintf(path, sizeof path, "%s/release.nvncap", dir);
    cfg_set("tex-release", on ? "1" : "0", "self-test");
    VkConfig cfg = {cfg_bool("vk-validation"), (int)cfg_int("vk-device"), 0, 0, dir, dir, 0, dir, "", dir, "release",
                    ".", NULL, 0};
    cfg.pools = cfg_str("vk-pools");
    const GfxBackend *be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (!be) return;
    memset(&g_rel, 0, sizeof g_rel);
    g_rel.in = be;
    GfxBackend held = *be;
    held.submit = rel_submit, held.pool = rel_pool, held.wait = rel_wait, held.finish = rel_finish;
    uint64_t validation_before = vk_backend_validation_count();
    ReplayOptions o = {0, 0};
    ReplayStats st;
    CHECK_EQ(replay_run(path, &held, &o, &st, why, sizeof why), 0);
    CHECK_EQ(st.frames, 3);
    if (cfg.validation) CHECK_EQ(vk_backend_validation_count() - validation_before, 0);
    const GfxHost *h = replay_host();
    uint64_t avail;
    const uint8_t *r1 = h->gpu_to_host(REL_READ1, &avail), *r2 = h->gpu_to_host(REL_READ2, &avail);
    const uint8_t *r3 = h->gpu_to_host(REL_READ3, &avail);
    CHECK(r1 && r2 && r3);
    if (r1 && r2 && r3) px[0] = pixel(r1, 40, 20), px[1] = pixel(r2, 48, 48), px[2] = pixel(r3, 40, 20);
    vk_tex_gc_counts(&given[0], &given[1], &given[2]);
}

// A finalized pool's texture image is given back once the GPU is done with it (counters back where they were), a
// use queued before the finalize still reads it (blue), and the same view id in a new pool at the same address
// shows the new pool's texels (0x33), not the old image; with --tex-release 0 the old image stays (blue), as before.
static void t_vk_tex_release(Cpu *c) {
    (void)c;
    char dir[1000], path[1100];
    if (st_vk_skipped("gfx-vk-tex-release")) return;
    CHECK(st_folder("vk-release", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    CHECK(write_shader(dir, 0xa1, VS_SPV, sizeof VS_SPV / 4, VS_JSON));
    CHECK(write_shader(dir, 0xb2, FS_SPV, sizeof FS_SPV / 4, FS_JSON));
    CHECK(write_shader(dir, 0xc3, FS_SPV, sizeof FS_SPV / 4, FS1_JSON));
    snprintf(path, sizeof path, "%s/release.nvncap", dir);
    CHECK(write_capture_with(path, release_frames));
    gfx_host_set(replay_host());
    int was = cfg_bool("tex-release");
    uint32_t px[3] = {0};
    uint64_t given[3] = {0};
    release_run(1, dir, px, given);
    CHECK_EQ(px[0], 0xffff0000u);   // blue: the copy queued before the finalize read the old image
    CHECK_EQ(px[1], 0x33333333u);   // the new pool's texels, sampled
    CHECK_EQ(px[2], 0x33333333u);   // and copied
    CHECK_EQ(g_rel.end_given, 1);    // the old image given back once the GPU was done...
    CHECK(given[1] >= 64 * 64 * 4);
    CHECK_EQ(g_rel.end_pending, 0);  // ...none left waiting for it
    CHECK_EQ(g_rel.end_images, g_rel.held_images);   // one given back, one made for the new pool
    CHECK_EQ(g_rel.end_bytes, g_rel.held_bytes);
    release_run(0, dir, px, given);
    CHECK_EQ(px[0], 0xffff0000u);
    CHECK_EQ(px[2], 0xffff0000u);   // as before: the old image, kept to the end of the run
    CHECK_EQ(given[0], 0);
    cfg_set("tex-release", was ? "1" : "0", "self-test");
    gfx_host_set(NULL);
}

static uint64_t upload_allocation_bytes(void) {
    uint64_t bytes = 0;
    for (uint32_t h = 0; h < g_vk.memp.memoryHeapCount; h++) bytes += ma_bytes(ma_row((int)h, "upload arena", NULL));
    return bytes;
}

// Three dedicated staging chunks stay available during the burst. Once idle, one backs the spare reserve.
static void check_idle_staging(void) {
    int trim = vk_mem_trim_set(-1);
    vk_mem_trim_set(1);
    VkArena arena = {0};
    VkBuffer buf;
    VkDeviceSize off;
    uint64_t base = upload_allocation_bytes(), now = plat_now_ns(), chunk = 16ull << 20;
    for (int i = 0; i < 3; i++) vk_arena_get(&arena, chunk, 16, &buf, &off);
    vk_arena_reset(&arena, now);
    uint64_t burst = upload_allocation_bytes() - base;
    CHECK(burst >= 3 * chunk);
    vk_arena_reset(&arena, now + 11000000000ull);
    CHECK_EQ(upload_allocation_bytes() - base, burst / 3);
    vk_mem_trim_set(trim);
}

// The allocation times' sums, and which images count as drawn into. doc: docs/dev/reference/vk-memory.md#priorities
static void t_vk_mem_times(Cpu *c) {
    (void)c;
    VkMemTimes t = {0};
    vk_mem_time_add(&t, 500, 1, 0), vk_mem_time_add(&t, 200, 0, 1), vk_mem_time_add(&t, 300, 1, 1);
    CHECK(t.n == 3 && t.failed == 1 && t.ns == 1000 && t.max_ns == 500);
    CHECK(t.match_n == 2 && t.match_ns == 500 && t.match_max_ns == 300);
    CHECK_EQ(vk_mem_is_target(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT), 0);
    CHECK_EQ(vk_mem_is_target(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), 1);
    CHECK_EQ(vk_mem_is_target(VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT), 1);
}

static PFN_vkAllocateMemory test_allocate;
static unsigned denied_blocks;
static VKAPI_ATTR VkResult VKAPI_CALL deny_large_block(VkDevice dev, const VkMemoryAllocateInfo *info,
                                                     const VkAllocationCallbacks *callbacks, VkDeviceMemory *mem) {
    if (info->allocationSize >= (64u << 20)) {
        denied_blocks++;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    return test_allocate(dev, info, callbacks, mem);
}

static unsigned refusals;
static VKAPI_ATTR VkResult VKAPI_CALL refuse_first(VkDevice dev, const VkMemoryAllocateInfo *info,
                                                 const VkAllocationCallbacks *callbacks, VkDeviceMemory *mem) {
    if (refusals) {
        refusals--;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    return test_allocate(dev, info, callbacks, mem);
}

// An image refused three times while memory is short is made at the fourth, and a target never shares a texture's block.
// type: one device-local memory type.
static void check_waits_and_priorities(uint32_t type) {
    VkMemoryRequirements big = {17u << 20, 256, 1u << type}, small = {16384, 256, 1u << type};
    VkAlloc a, b;
    uint64_t waits = mem_wait_count(), calls = vk_mem_times().n, failed = vk_mem_times().failed;
    test_allocate = vkAllocateMemory;
    refusals = 3;
    vkAllocateMemory = refuse_first;
    int ok = vk_mem_alloc_image_wait(&big, 0, &a, "self-test image");
    vkAllocateMemory = test_allocate;
    CHECK_EQ(ok, cfg_int("mem-wait") != 0);
    if (ok) {
        CHECK_EQ(mem_wait_count(), waits + 1);
        CHECK(vk_mem_times().n == calls + 4 && vk_mem_times().failed == failed + 3);
        vk_mem_free(&a);
    }
    if (!g_vk.caps.memory_priority || !cfg_bool("vk-mem-priority")) return;
    CHECK(vk_mem_alloc_image(&small, 0, &a, "self-test image"));
    CHECK(vk_mem_alloc_image(&small, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &b, "self-test image"));
    CHECK(a.mem != b.mem);
    vk_mem_free(&a), vk_mem_free(&b);
}

// The blocks' free lists never drop a range: 1,200 buffers of 16 KiB, every other one freed (600 holes in a block,
// past the 512 the fixed list held), then the rest; the free ranges and allocations still add up to every block.
// doc: docs/dev/reference/vk-memory.md#device-memory
static void t_vk_mem_holes(Cpu *c) {
    (void)c;
    char why[512], dir[1000];
    if (st_vk_skipped("gfx-vk-mem-holes")) return;
    CHECK(st_folder("vk", dir, sizeof dir));
    VkConfig cfg = {cfg_bool("vk-validation"), (int)cfg_int("vk-device"), 0, 0, dir, dir, 0, dir, "", dir, "holes", ".",
                    NULL, 0};
    const GfxBackend *be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (!be) return;
    enum { N = 1200 };
    VkDeviceSize granularity = g_vk.caps.limits.bufferImageGranularity;
    g_vk.caps.limits.bufferImageGranularity = 65536;
    VkBuf *b = calloc(N, sizeof *b);
    int made = 0;
    for (int i = 0; b && i < N; i++)
        made += vk_buf_make(&b[i], 16u << 10, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                            "self-test holes");
    CHECK_EQ(made, N);
    if (made == N) {
        // This idle device has no jobs in flight. Force a new image block beside the live
        // buffers in the very same memory type, then refuse a full block but allow 16 KiB.
        VkMemoryRequirements req = {16384, 256, 1u << b[0].a.type};
        VkAlloc img;
        test_allocate = vkAllocateMemory;
        denied_blocks = 0;
        vkAllocateMemory = deny_large_block;
        int ok = vk_mem_alloc(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &img, "self-test image");
        vkAllocateMemory = test_allocate;
        CHECK(ok);
        if (ok) {
            CHECK(img.mem != b[0].a.mem);
            if (denied_blocks) CHECK_EQ(img.block, UINT32_MAX);
            vk_mem_free(&img);
        }
        CHECK(vk_mem_alloc(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &img, "self-test image"));
        CHECK(img.mem != b[0].a.mem);
        vk_mem_free(&img);
        check_waits_and_priorities(b[0].a.type);
    }
    g_vk.caps.limits.bufferImageGranularity = granularity;
    int most;
    for (int i = 0; b && i < N; i += 2) vk_buf_free(&b[i]);
    CHECK(vk_mem_consistent(&most));
    CHECK(most > 512);   // the case: more holes in one block than the old list held
    for (int i = 1; b && i < N; i += 2) vk_buf_free(&b[i]);
    CHECK(vk_mem_consistent(&most));
    free(b);
    check_idle_staging();
    be->finish();
}

// A mirror's 64 KiB granules: frame 1 draws with a uniform block far into pool A (blue; read in place, the mirror is
// made after the job), the CPU rewrites it (yellow), frame 2 reads only the pool's first granule (green), frame 3 the
// far block again. With --vk-mirror-sync use frame 2's refresh asks only for the granule it reads: the far block's
// written page must still be copied before frame 3 (the host's bits for it kept), or frame 3 draws the old blue.
#define MG_UBO (A + 0x60000)
static void mirror_granule_frames(Cap *c) {
    float quad[4][2] = {{-1, -1}, {0, -1}, {-1, 1}, {0, 1}};   // a strip: the target's left half
    float green[8] = {0, 1, 0, 1, 0, 0, 0, 0}, blue[8] = {0, 0, 1, 1, 0, 0, 0, 0}, yellow[8] = {1, 1, 0, 1, 0, 0, 0, 0};
    memory(c, VP_VTX, quad, sizeof quad), memory(c, A + 0x2000, green, sizeof green);
    memory(c, MG_UBO, blue, sizeof blue);
    static const uint64_t ubo[3] = {MG_UBO, A + 0x2000, MG_UBO}, out[3] = {READBACK, READBACK2, READBACK3};
    for (int f = 0; f < 3; f++) {
        if (f == 1) memory(c, MG_UBO, yellow, sizeof yellow);
        g_nops = g_count = 0;
        OP(SetTexturePool, A + 0x10000, 16ull);
        OP(SetSamplerPool, A + 0x11000, 16ull);
        OP(SetRenderTargets, 1ull, (uint64_t)RT_VIEW, 0ull);
        OP(SetViewport, 0ull, 0ull, 64ull, 64ull);
        OP(SetScissor, 0ull, 0ull, 64ull, 64ull);
        OP(ClearTexture, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), f2(1, 0), f2(0, 1), 15ull);   // red
        OP(BindProgram, (uint64_t)PROGRAM, 3ull);
        // Switch between two pipeline keys using the same program. Revisit the sparse stream
        // after a draw using slot zero. Each half must bind the stream even after a split.
        uint64_t stream = f == 1 ? 0 : 3;
        OP(BindVertexAttribState, 1ull, ((uint64_t)NVN_FORMAT_RG32F << 21) | (1ull << 6) | stream);
        OP(BindVertexStreamState, 4ull, 8ull, 0ull, 0ull, 8ull);
        OP(BindVertexBuffer, stream, VP_VTX, (uint64_t)sizeof quad);
        // A GPU write to CPU-visible memory in the middle frame, read by the part submitted after it.
        if (f == 1) OP(CopyBufferToBuffer, A + 0x2000, UBO_GPU, 32ull, 0ull);
        OP(BindUniformBuffer, 1ull, 0ull, ubo[f], 32ull);
        // Both strips depend on identical guest bindings across a potential early submission.
        OP(SetScissor, 0ull, 0ull, 16ull, 64ull);
        OP(DrawArrays, 5ull, 0ull, 4ull);
        OP(Barrier, 0ull);
        OP(SetScissor, 16ull, 0ull, 16ull, 64ull);
        OP(DrawArrays, 5ull, 0ull, 4ull);
        OP(Barrier, 0ull);
        OP(CopyTextureToBuffer, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), out[f], 0ull);
        submit_present(c, (uint64_t)f + 1);
    }
    uint64_t frames = 3;
    rec(c, 11, &frames, 8, NULL, 0);
}

// 48 pictures, each with the colour the GPU copied into a small uniform block just before (one page the CPU also writes
// beside it, each time), but the last, whose colour the CPU writes. Once the page is steady its results live in a copy
// (vk_pool_small.c): each picture still has its own colour, and the page ends with what was written last.
// doc: docs/dev/reference/vk-backend.md#frame-overlap
#define SMALL (A + 0x62000)
enum { SMALL_FRAMES = 48 };
static const float SMALL_COLOUR[3][8] = {{0, 0, 1, 1}, {0, 1, 0, 1}, {1, 1, 0, 1}};   // blue, green, yellow
static void small_result_frames(Cap *c) {
    float quad[4][2] = {{-1, -1}, {0, -1}, {-1, 1}, {0, 1}};
    memory(c, VP_VTX, quad, sizeof quad);
    for (uint32_t f = 0; f < SMALL_FRAMES; f++) {
        static const uint64_t out[3] = {READBACK, READBACK2, READBACK3};
        int last = f == SMALL_FRAMES - 1;
        memory(c, last ? SMALL : A + 0x2000, SMALL_COLOUR[f % 3], sizeof SMALL_COLOUR[0]);
        memory(c, SMALL + 0x80, &f, sizeof f);
        g_nops = g_count = 0;
        OP(SetTexturePool, A + 0x10000, 16ull);
        OP(SetSamplerPool, A + 0x11000, 16ull);
        OP(SetRenderTargets, 1ull, (uint64_t)RT_VIEW, 0ull);
        OP(SetViewport, 0ull, 0ull, 64ull, 64ull);
        OP(SetScissor, 0ull, 0ull, 64ull, 64ull);
        OP(ClearTexture, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), f2(1, 0), f2(0, 1), 15ull);   // red
        OP(BindProgram, (uint64_t)PROGRAM, 3ull);
        OP(BindVertexAttribState, 1ull, ((uint64_t)NVN_FORMAT_RG32F << 21) | (1ull << 6));
        OP(BindVertexStreamState, 1ull, 8ull);
        OP(BindVertexBuffer, 0ull, VP_VTX, (uint64_t)sizeof quad);
        if (!last) OP(CopyBufferToBuffer, A + 0x2000, SMALL, 32ull, 0ull);
        OP(Barrier, 0ull);
        OP(BindUniformBuffer, 1ull, 0ull, SMALL, 32ull);
        OP(DrawArrays, 5ull, 0ull, 4ull);
        OP(Barrier, 0ull);
        OP(CopyTextureToBuffer, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), out[f % 3], 0ull);
        submit_present(c, (uint64_t)f + 1);
    }
    uint64_t frames = SMALL_FRAMES;
    rec(c, 11, &frames, 8, NULL, 0);
}

// One of the captures above replayed with every pass boundary a submission: want[k] is the drawn half's colour in
// readback k, the other half the clear's red.
static void replay_case(const char *name, void (*frames)(Cap *), const uint32_t want[3]) {
    if (st_vk_skipped(name)) return;
    char why[512], dir[1000], path[1100];
    CHECK(st_folder(name, dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    CHECK(write_shader(dir, 0xa1, VS_SPV, sizeof VS_SPV / 4, VS_JSON));
    CHECK(write_shader(dir, 0xb2, FS_SPV, sizeof FS_SPV / 4, FS_JSON));
    CHECK(write_shader(dir, 0xc3, FS_SPV, sizeof FS_SPV / 4, FS1_JSON));
    snprintf(path, sizeof path, "%s/case.nvncap", dir);
    CHECK(write_capture_with(path, frames));
    gfx_host_set(replay_host());
    VkConfig cfg = {cfg_bool("vk-validation"), (int)cfg_int("vk-device"), 0, 0, dir, dir, 0, dir, "", dir,
                    "granules", ".", NULL, 0};
    cfg.pools = cfg_str("vk-pools");
    cfg.submit_draws = 1;
    const GfxBackend *be = vk_backend_make(&cfg, why, sizeof why);
    CHECK(be != NULL);
    if (!be) {
        rt_say("selftest: gfx-vk-replay-mirror-sync: the Vulkan back end could not be made: %s", why);
        gfx_host_set(NULL);
        return;
    }
    uint64_t validation_before = vk_backend_validation_count();
    ReplayOptions o = {0, 0};
    ReplayStats st;
    CHECK_EQ(replay_run(path, be, &o, &st, why, sizeof why), 0);
    static const uint64_t out[3] = {READBACK, READBACK2, READBACK3};
    for (int f = 0; f < 3; f++) {
        uint64_t avail;
        const uint8_t *img = replay_host()->gpu_to_host(out[f], &avail);
        CHECK(img && avail >= 64 * 256);
        if (img && avail >= 64 * 256) {
            CHECK_EQ(pixel(img, 8, 32), want[f]);
            CHECK_EQ(pixel(img, 16, 32), want[f]);
            CHECK_EQ(pixel(img, 48, 32), 0xff0000ffu);   // red: the clear
        }
    }
    if (cfg.validation) CHECK_EQ(vk_backend_validation_count() - validation_before, 0);
    gfx_host_set(NULL);
}

// Picture 1: the left half drawn blue, a green square put on the picture's middle, then the left half drawn with the
// middle pixel of the target itself. Pictures 2 and 3: stencil 0x35 everywhere, its high bits cleared to 0xC0, drawn
// where the stencil is 0xC5, then where its low bits are 5.
#define DS_VIEW 9
static void target_frames(Cap *c) {
    float quad[4][2] = {{-1, -1}, {0, -1}, {-1, 1}, {0, 1}};
    memory(c, VP_VTX, quad, sizeof quad);
    uint64_t size;
    texview(c, DS_VIEW, 64, 64, B + 0x60000, NVN_FORMAT_DEPTH24_STENCIL8, &size);
    NvnDescriptor own = {NVN_DESC_TEXTURE, RT_VIEW, {0}};
    memory(c, A + 0x10000 + 6 * 32, &own, sizeof own);
    static const uint64_t out[3] = {READBACK, READBACK2, READBACK3};
    for (uint32_t f = 0; f < 3; f++) {
        memory(c, A + 0x2300, SMALL_COLOUR[f ? 1 : 0], sizeof SMALL_COLOUR[0]);
        g_nops = g_count = 0;
        OP(SetTexturePool, A + 0x10000, 16ull);
        OP(SetSamplerPool, A + 0x11000, 16ull);
        OP(SetRenderTargets, 1ull, (uint64_t)RT_VIEW, f ? (uint64_t)DS_VIEW : 0ull);
        OP(SetViewport, 0ull, 0ull, 64ull, 64ull);
        OP(SetScissor, 0ull, 0ull, 64ull, 64ull);
        OP(ClearTexture, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), f2(1, 0), f2(0, 1), 15ull);   // red
        OP(BindProgram, (uint64_t)PROGRAM, 3ull);
        OP(BindVertexAttribState, 1ull, ((uint64_t)NVN_FORMAT_RG32F << 21) | (1ull << 6));
        OP(BindVertexStreamState, 1ull, 8ull);
        OP(BindVertexBuffer, 0ull, VP_VTX, (uint64_t)sizeof quad);
        OP(BindUniformBuffer, 1ull, 0ull, A + 0x2300, 32ull);
        if (f) {
            OP(ClearDepthStencil, f2(1, 0), 1ull, 0x35ull, 0xffull);
            OP(ClearDepthStencil, f2(1, 0), 0ull, 0xc0ull, 0xf0ull);
            OP(BindDepthStencilState, 0x1113111300000084ull);   // no depth test; stencil EQUAL, nothing written
            OP(SetStencilRef, (uint64_t)NVN_FACE_FRONT_AND_BACK, f == 1 ? 0xc5ull : 0x05ull);
            OP(SetStencilValueMask, (uint64_t)NVN_FACE_FRONT_AND_BACK, f == 1 ? 0xffull : 0x0full);
        }
        OP(DrawArrays, 5ull, 0ull, 4ull);
        if (!f) {
            OP(ClearTexture, (uint64_t)RT_VIEW, i2(28, 28), i2(0, 8), i2(8, 1), f2(0, 1), f2(0, 1), 15ull);   // green
            OP(BindUniformBuffer, 1ull, 0ull, A + 0x2200, 32ull);   // the texture's middle
            OP(BindTexture, 1ull, 0ull, 6ull | 3ull << 20);
            OP(DrawArrays, 5ull, 0ull, 4ull);
        }
        OP(Barrier, 0ull);
        OP(CopyTextureToBuffer, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), out[f], 0ull);
        submit_present(c, f + 1ull);
    }
    uint64_t frames = 3;
    rec(c, 11, &frames, 8, NULL, 0);
}

// doc: docs/dev/reference/vk-backend.md#a-draw-that-reads-its-own-target
static void t_vk_own_target(Cpu *c) {
    (void)c;
    VkTexView target = {.image = (VkImage)(uintptr_t)8, .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .layers = 1, .levels = 1,
                        .samples = 1, .type = VK_IMAGE_VIEW_TYPE_2D}, read = target;
    CHECK(vk_feedback_same(&read, &target));
    read.base_level = 1;                    // another level of the image, as a mip chain is made
    CHECK(!vk_feedback_same(&read, &target));
    read = target, read.levels = 4;
    CHECK(!vk_feedback_same(&read, &target));
    read = target, read.image = (VkImage)(uintptr_t)16;
    CHECK(!vk_feedback_same(&read, &target));
    static const uint32_t want[3] = {0xff00ff00u, 0xff00ff00u, 0xff00ff00u};
    replay_case("gfx-vk-own-target", target_frames, want);
}

static void mirror_granule_case(void) {
    static const uint32_t want[3] = {0xffff0000u, 0xff00ff00u, 0xff00ffffu};   // blue, green, yellow
    replay_case("vk-mirror-granules", mirror_granule_frames, want);
}

static void small_result_case(int copies) {
    static const uint32_t want[3] = {0xffff0000u, 0xff00ff00u, 0xff00ffffu};
    replay_case("vk-small-results", small_result_frames, want);
    if (st_vk_skipped("gfx-vk-replay-mirror-sync")) return;
    uint64_t avail;
    const uint8_t *page = replay_host()->gpu_to_host(SMALL, &avail);
    uint32_t beside = 0;
    CHECK(page && avail >= 0x84);
    if (!page || avail < 0x84) return;
    memcpy(&beside, page + 0x80, 4);
    CHECK_EQ(beside, SMALL_FRAMES - 1);
    CHECK(!memcmp(page, SMALL_COLOUR[(SMALL_FRAMES - 1) % 3], 16));
    CHECK_EQ(vk_pool_small_results() > 0, copies);
}

// The synthetic capture with mirrors forced, once for each --vk-mirror-sync and once more for use with
// --vk-mirror-early: frame 3's CPU rewrite of a block the GPU read two frames before (an idle mirror) is drawn, and the
// GPU's copy into a uniform block is read where it wrote; then mirror_granule_frames (with early mirrors frame 1 reads
// the far block through a mirror made during its recording: blue, then yellow and green as without). Without host
// write tracking (Linux) mirrors fall back to in-place reads and this checks the pictures only.
// doc: docs/dev/reference/vk-memory.md#mirror-refresh, docs/dev/reference/vk-memory.md#mirror-early
static void t_vk_replay_mirror_sync(Cpu *c) {
    char pools[64], sync[64], early[8], ahead[8];
    snprintf(pools, sizeof pools, "%s", cfg_str("vk-pools")), snprintf(sync, sizeof sync, "%s", cfg_str("vk-mirror-sync"));
    snprintf(early, sizeof early, "%d", cfg_bool("vk-mirror-early"));
    snprintf(ahead, sizeof ahead, "%d", cfg_bool("vk-mirror-ahead"));
    cfg_set("vk-pools", "mirror", "self-test");
    static const char *const modes[] = {"use", "job", "use", "use", "lazy"};
    for (unsigned i = 0; i < sizeof modes / sizeof modes[0]; i++) {
        cfg_set("vk-mirror-sync", modes[i], "self-test");
        cfg_set("vk-mirror-early", i >= 2 ? "1" : "0", "self-test");
        cfg_set("vk-mirror-ahead", i == 3 ? "1" : "0", "self-test");
        t_vk_replay(c);
        int mode;
        uint64_t mirrors, copied, back;
        vk_pool_counts(&mode, &mirrors, &copied, &back);
        // the early ones were made (with write tracking: mirrors at all); none without the switch
        if (mode == 1) CHECK(i >= 2 ? vk_pool_mirrors_early() > 0 : vk_pool_mirrors_early() == 0);
        mirror_granule_case();
        // two barriers a frame, each after a draw: every one a submission, but where a job's refresh is whole
        int use = mode == 1 && !strcmp(modes[i], "use");
        CHECK_EQ(vk_sync_prefixes(), mode == 0 || use ? 6 : 0);
        small_result_case(mode == 1 && strcmp(modes[i], "job") && cfg_bool("vk-frame-overlap"));
    }
    cfg_set("vk-pools", pools, "self-test"), cfg_set("vk-mirror-sync", sync, "self-test");
    cfg_set("vk-mirror-early", early, "self-test"), cfg_set("vk-mirror-ahead", ahead, "self-test");
}

// The synthetic capture once for each --vk-pools-lazy (0: every pool imported when made; 1: a pool the CPU cannot
// access at its first use; 2: helper imports; 3: stage read-only mirrors): each run's pictures are checked by
// t_vk_replay, and each read-back region holds the same bytes in all four. The regions are zeroed before each run
// (the replay's pools keep their memory from run to run), so a run that drew nothing cannot pass on an earlier run's
// pictures. doc: docs/dev/reference/vk-memory.md#lazy-import
static void t_vk_replay_pools_lazy(Cpu *c) {
    static const uint64_t AT[] = {READBACK, READBACK2, READBACK3, READBACK3 + 0x4000, BLIT_READBACK,
                                  BLIT_READBACK + 0x4000, BLIT_READBACK + 0x8000};
    enum { N = sizeof AT / sizeof AT[0], BYTES = 0x4000 };
    static uint8_t first[N][BYTES];
    if (st_vk_skipped("gfx-vk-replay-pools-lazy")) return;
    char was[16];
    snprintf(was, sizeof was, "%lld", cfg_int("vk-pools-lazy"));
    for (int v = 0; v < 4; v++) {
        char value[4];
        snprintf(value, sizeof value, "%d", v);
        cfg_set("vk-pools-lazy", value, "self-test");
        const GfxHost *h = replay_host();
        uint64_t avail;
        for (int k = 0; k < N; k++) {
            uint8_t *at = h->gpu_to_host(AT[k], &avail);
            if (at && avail >= BYTES) memset(at, 0, BYTES);
        }
        t_vk_replay(c);
        int mode;
        uint64_t mirrors, copied, back;
        vk_pool_counts(&mode, &mirrors, &copied, &back);
        VkPoolImports n;
        vk_pool_imports(&n);
        if (mode != 2) {   // copies (no host import, --vk-pools copy) are made when the pool is: nothing waits
            CHECK_EQ(n.lazy > 0, v > 0);           // pool B: the GPU's only
            CHECK_EQ(n.queued + n.staged > 0, v >= 2);   // pool A, aligned and tracked or helper fallback
            if (v != 3) CHECK_EQ(n.staged, 0);
            CHECK_EQ(n.queued, n.helper + n.first_queued + n.dropped + n.waiting);
        }
        for (int k = 0; k < N; k++) {
            const uint8_t *at = h->gpu_to_host(AT[k], &avail);
            CHECK(at && avail >= BYTES);
            if (!at || avail < BYTES) continue;
            if (!v) memcpy(first[k], at, BYTES);
            else if (memcmp(first[k], at, BYTES)) {
                rt_say("selftest: gfx-vk-replay-pools-lazy: --vk-pools-lazy %d gives other bytes than 0 at %#llx", v,
                       (unsigned long long)AT[k]);
                CHECK(0);
            }
        }
    }
    cfg_set("vk-pools-lazy", was, "self-test");
}

// The same pictures with the recorder thread and without it, and the thread made the calls only when it is on.
// doc: docs/dev/reference/vk-backend.md#the-recorder-thread
static void t_vk_recorder(Cpu *c) {
    (void)c;
    if (st_vk_skipped("gfx-vk-recorder")) return;
    char was[8];
    snprintf(was, sizeof was, "%d", cfg_bool("vk-recorder"));
    for (int on = 0; on < 2; on++) {
        cfg_set("vk-recorder", on ? "1" : "0", "self-test");
        mirror_granule_case();
        CHECK_EQ(vk_record_calls() > 0, on);
        replay_case("vk-recorder", small_result_frames, (const uint32_t[3]){0xffff0000u, 0xff00ff00u, 0xff00ffffu});
        CHECK_EQ(vk_record_calls() > 0, on);
    }
    // descriptors whole, in small packets, and small ones unpacked and compared
    char small[8];
    snprintf(small, sizeof small, "%d", (int)cfg_int("vk-record-compact"));
    for (int mode = 0; mode < 3; mode++) {
        char value[4];
        snprintf(value, sizeof value, "%d", mode);
        cfg_set("vk-record-compact", value, "self-test");
        replay_case("vk-record-compact", small_result_frames, (const uint32_t[3]){0xffff0000u, 0xff00ff00u, 0xff00ffffu});
        uint64_t wrong, sets = vk_record_small(&wrong);
        if (g_vk.caps.max_push_descriptors >= 32 || !mode) CHECK_EQ(sets > 0, mode > 0);
        CHECK_EQ(wrong, 0);
    }
    cfg_set("vk-record-compact", small, "self-test");
    // the earlier poll, and groups larger than these pictures' calls: only the drain publishes them
    char poll[16], batch[16];
    snprintf(poll, sizeof poll, "%d", (int)cfg_int("vk-recorder-poll"));
    snprintf(batch, sizeof batch, "%d", (int)cfg_int("vk-recorder-batch"));
    cfg_set("vk-recorder-poll", "0", "self-test");
    cfg_set("vk-recorder-batch", "65536", "self-test");
    replay_case("vk-recorder-batch", small_result_frames, (const uint32_t[3]){0xffff0000u, 0xff00ff00u, 0xff00ffffu});
    CHECK(vk_record_calls() > 0);
    cfg_set("vk-recorder-poll", poll, "self-test");
    cfg_set("vk-recorder-batch", batch, "self-test");
    cfg_set("vk-recorder", was, "self-test");
}

// The same pictures with each --vk-barrier-skip. Every frame has two game barriers, each just after a pass of draws:
// their second full barrier goes with 1, and that is the only difference in the number written.
// doc: docs/dev/reference/vk-backend.md#barriers
static void t_vk_barrier_skip(Cpu *c) {
    (void)c;
    if (st_vk_skipped("gfx-vk-barrier-skip")) return;
    int was = cfg_bool("vk-barrier-skip");
    VkBarrierCounts n[2];
    for (int i = 0; i < 2; i++) {
        cfg_set("vk-barrier-skip", i ? "1" : "0", "self-test");
        mirror_granule_case();
        vk_exec_barrier_counts(&n[i]);
        CHECK_EQ(n[i].repeated, i ? 6 : 0);
        CHECK_EQ(n[i].written + n[i].repeated, n[0].written);
    }
    cfg_set("vk-barrier-skip", was ? "1" : "0", "self-test");
}

// Pictures of draws in one open pass, where only a change of state between two of them makes the picture right.
// Frame 1: a viewport of half the width, then the whole one. Frame 2: yellow draws under rasterizer discard and under a
// closed channel mask, which must leave the green. Frame 3: the attribute moves from a stream of zeros to the strip.
// doc: docs/dev/reference/vk-backend.md#kept-between-draws
static void kept_frames(Cap *c) {
    float quad[4][2] = {{-1, -1}, {0, -1}, {-1, 1}, {0, 1}}, none[4][2] = {{0}};
    float green[8] = {0, 1, 0, 1}, blue[8] = {0, 0, 1, 1}, yellow[8] = {1, 1, 0, 1};
    memory(c, VP_VTX, quad, sizeof quad), memory(c, VP_VTX + 0x100, none, sizeof none);
    memory(c, A + 0x2000, blue, sizeof blue), memory(c, A + 0x2100, green, sizeof green);
    memory(c, A + 0x2200, yellow, sizeof yellow);
    static const uint64_t out[3] = {READBACK, READBACK2, READBACK3}, ubo[3] = {A + 0x2000, A + 0x2100, A + 0x2200};
    const uint64_t attribute = (uint64_t)NVN_FORMAT_RG32F << 21 | 1ull << 6;
    for (int f = 0; f < 3; f++) {
        g_nops = g_count = 0;
        OP(SetTexturePool, A + 0x10000, 16ull);
        OP(SetSamplerPool, A + 0x11000, 16ull);
        OP(SetRenderTargets, 1ull, (uint64_t)RT_VIEW, 0ull);
        OP(SetViewport, 0ull, 0ull, f ? 64ull : 32ull, 64ull);
        OP(SetScissor, 0ull, 0ull, 64ull, 64ull);
        OP(ClearTexture, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), f2(1, 0), f2(0, 1), 15ull);   // red
        OP(BindProgram, (uint64_t)PROGRAM, 3ull);
        OP(BindTexture, 1ull, 0ull, 5ull | 3ull << 20);
        OP(BindVertexAttribState, 1ull, attribute | (f == 2 ? 3 : 0));
        OP(BindVertexStreamState, 4ull, 8ull, 0ull, 0ull, 8ull);
        OP(BindVertexBuffer, 0ull, VP_VTX, (uint64_t)sizeof quad);
        OP(BindVertexBuffer, 3ull, VP_VTX + 0x100, (uint64_t)sizeof none);
        OP(BindUniformBuffer, 1ull, 0ull, ubo[f], 32ull);
        OP(DrawArrays, 5ull, 0ull, 4ull);
        if (f == 0) {
            OP(DrawArrays, 5ull, 0ull, 4ull);
            OP(SetViewport, 0ull, 0ull, 64ull, 64ull);
            OP(DrawArrays, 5ull, 0ull, 4ull);
        } else if (f == 1) {
            OP(DrawArrays, 5ull, 0ull, 4ull);
            OP(BindUniformBuffer, 1ull, 0ull, ubo[2], 32ull);
            OP(SetRasterizerDiscard, 1ull);
            OP(DrawArrays, 5ull, 0ull, 4ull);
            OP(SetRasterizerDiscard, 0ull);
            OP(BindChannelMaskState, 0ull);
            OP(DrawArrays, 5ull, 0ull, 4ull);
            OP(BindChannelMaskState, 0xffffffffull);
        } else {
            OP(BindVertexAttribState, 1ull, attribute);
            OP(DrawArrays, 5ull, 0ull, 4ull);
        }
        OP(Barrier, 0ull);
        OP(CopyTextureToBuffer, (uint64_t)RT_VIEW, i2(0, 0), i2(0, 64), i2(64, 1), out[f], 0ull);
        submit_present(c, (uint64_t)f + 1);
    }
    uint64_t frames = 3;
    rec(c, 11, &frames, 8, NULL, 0);
}

static void t_vk_kept(Cpu *c) {
    (void)c;
    if (st_vk_skipped("gfx-vk-kept")) return;
    static const char *const KEY[3] = {"vk-keep-pipeline", "vk-keep-state", "vk-keep-textures"};
    // Of nine draws. The first of a pass keeps nothing; a view is looked up once a recording. One pipeline less when the
    // first draw's bind closes the pass to fill the texture.
    static const uint64_t KEPT[KEEP_N] = {[KEEP_PIPELINE] = 4, [KEEP_VIEWPORTS] = 5, [KEEP_RASTER] = 4,
                                          [KEEP_TEXTURES] = 6};
    char was[3][8];
    int stats = cfg_bool("vk-pass-stats");
    for (int k = 0; k < 3; k++) snprintf(was[k], sizeof was[k], "%d", (int)cfg_int(KEY[k]));
    for (int mode = KEEP_OFF; mode <= KEEP_CHECK; mode++) {
        char value[4];
        snprintf(value, sizeof value, "%d", mode);
        for (int k = 0; k < 3; k++) cfg_set(KEY[k], value, "self-test");
        cfg_set("vk-pass-stats", mode == KEEP_CHECK ? "1" : "0", "self-test");   // its timestamps, under the validation
        replay_case("vk-kept", kept_frames, (const uint32_t[3]){0xffff0000u, 0xff00ff00u, 0xff00ffffu});
        for (int i = 0; i < KEEP_N; i++) {
            CHECK_EQ(g_keep[i].asked, mode ? 9 : 0);
            uint64_t want = mode ? KEPT[i] : 0;
            if (i == KEEP_PIPELINE && mode && g_keep[i].kept == want - 1) want--;
            CHECK_EQ(g_keep[i].kept, want);
            CHECK_EQ(g_keep[i].wrong, 0);
        }
        mirror_granule_case();   // the same draws in parts: a new command buffer has none of the recorded state
        for (int i = 0; i < KEEP_N; i++) CHECK_EQ(g_keep[i].wrong, 0);
    }
    for (int k = 0; k < 3; k++) cfg_set(KEY[k], was[k], "self-test");
    cfg_set("vk-pass-stats", stats ? "1" : "0", "self-test");
}

// The recorder's poll, without a device: its length is the time asked for, whatever a pause takes, and a new head
// ends it at once.
static void store_later(void *word) {
    plat_sleep_ns(5000000);
    __atomic_store_n((uint64_t *)word, 8, __ATOMIC_RELEASE);
}

static void t_vk_record_poll(Cpu *c) {
    (void)c;
    static uint64_t word;
    word = 7;
    uint64_t best = UINT64_MAX;   // the shortest of several: the system can take the processor away during any one
    for (int i = 0; i < 50; i++) {
        uint64_t t0 = plat_now_ns();
        CHECK_EQ(vk_record_poll(&word, 7, 200), 7);
        uint64_t took = plat_now_ns() - t0;
        CHECK(took >= 200000);
        if (took < best) best = took;
    }
    CHECK(best < 400000);
    CHECK_EQ(vk_record_poll(&word, 7, 0), 7);
    uint64_t t0 = plat_now_ns();
    CHECK_EQ(vk_record_poll(&word, 6, 1000000), 7);   // past it already
    PlatThread *t = plat_thread_start(store_later, &word, 0, "record poll");
    CHECK(t != NULL);
    if (!t) return;
    CHECK_EQ(vk_record_poll(&word, 7, 2000000), 8);
    CHECK(plat_now_ns() - t0 < 1000000000ull);
    plat_thread_join(t);
}

const SelfTest st_vk[] = {
    {"gfx-vk-astc-upload", NULL, t_vk_astc_upload},
    {"gfx-vk-swizzle", NULL, t_vk_swizzle},
    {"gfx-vk-replay", NULL, t_vk_replay},
    {"gfx-vk-replay-mirror-sync", NULL, t_vk_replay_mirror_sync},
    {"gfx-vk-replay-pools-lazy", NULL, t_vk_replay_pools_lazy},
    {"gfx-vk-recorder", NULL, t_vk_recorder},
    {"gfx-vk-barrier-skip", NULL, t_vk_barrier_skip},
    {"gfx-vk-kept", NULL, t_vk_kept},
    {"vk-record-poll", NULL, t_vk_record_poll},
    {"gfx-vk-import", NULL, t_vk_import},
    {"gfx-vk-window-closed", NULL, t_vk_window_closed},
    {"gfx-vk-cache-autosave", NULL, t_vk_cache_autosave},
    {"gfx-vk-shader-by-key", NULL, t_vk_shader_by_key},
    {"gfx-vk-view-ids", NULL, t_vk_view_ids},
    {"gfx-vk-prewarm", NULL, t_vk_prewarm},
    {"gfx-vk-viewport-fix", NULL, t_vk_viewport_fix},
    {"gfx-vk-own-target", NULL, t_vk_own_target},
    {"gfx-vk-tex-release", NULL, t_vk_tex_release},
    {"gfx-vk-mem-holes", NULL, t_vk_mem_holes},
    {"vk-mem-times", NULL, t_vk_mem_times},
    {NULL, NULL, NULL},
};
