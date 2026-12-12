// A synthetic position slice and replay recorder, with two rectangles, depth-only shadow and a late HUD.
#include <stdio.h>
#include <string.h>
#include "selftest.h"
#include "vk/vk_temporal.h"

// glslc -O: gl_Position = location0 * binding0.x; varying_color = binding1.y (two uniform vec4 blocks).
static uint32_t vertex[] = {
    0x7230203,  0x10000, 0xd000b, 0x22,    0x0,     0x20011, 0x1,     0x6000b, 0x1,        0x4c534c47, 0x6474732e,
    0x3035342e, 0x0,     0x3000e, 0x0,     0x1,     0x8000f, 0x0,     0x4,     0x6e69616d, 0x0,        0xd,
    0x11,       0x1c,    0x30047, 0xb,     0x2,     0x50048, 0xb,     0x0,     0xb,        0x0,        0x50048,
    0xb,        0x1,     0xb,     0x1,     0x50048, 0xb,     0x2,     0xb,     0x3,        0x50048,    0xb,
    0x3,        0xb,     0x4,     0x40047, 0x11,    0x1e,    0x0,     0x30047, 0x13,       0x2,        0x50048,
    0x13,       0x0,     0x23,    0x0,     0x40047, 0x15,    0x21,    0x0,     0x40047,    0x15,       0x22,
    0x0,        0x40047, 0x1c,    0x1e,    0x0,     0x30047, 0x1d,    0x2,     0x50048,    0x1d,       0x0,
    0x23,       0x0,     0x40047, 0x1f,    0x21,    0x1,     0x40047, 0x1f,    0x22,       0x0,        0x20013,
    0x2,        0x30021, 0x3,     0x2,     0x30016, 0x6,     0x20,    0x40017, 0x7,        0x6,        0x4,
    0x40015,    0x8,     0x20,    0x0,     0x4002b, 0x8,     0x9,     0x1,     0x4001c,    0xa,        0x6,
    0x9,        0x6001e, 0xb,     0x7,     0x6,     0xa,     0xa,     0x40020, 0xc,        0x3,        0xb,
    0x4003b,    0xc,     0xd,     0x3,     0x40015, 0xe,     0x20,    0x1,     0x4002b,    0xe,        0xf,
    0x0,        0x40020, 0x10,    0x1,     0x7,     0x4003b, 0x10,    0x11,    0x1,        0x3001e,    0x13,
    0x7,        0x40020, 0x14,    0x2,     0x13,    0x4003b, 0x14,    0x15,    0x2,        0x40020,    0x16,
    0x2,        0x7,     0x40020, 0x1a,    0x3,     0x7,     0x4003b, 0x1a,    0x1c,       0x3,        0x3001e,
    0x1d,       0x7,     0x40020, 0x1e,    0x2,     0x1d,    0x4003b, 0x1e,    0x1f,       0x2,        0x50036,
    0x2,        0x4,     0x0,     0x3,     0x200f8, 0x5,     0x4003d, 0x7,     0x12,       0x11,       0x50041,
    0x16,       0x17,    0x15,    0xf,     0x4003d, 0x7,     0x18,    0x17,    0x50085,    0x7,        0x19,
    0x12,       0x18,    0x50041, 0x1a,    0x1b,    0xd,     0xf,     0x3003e, 0x1b,       0x19,       0x50041,
    0x16,       0x20,    0x1f,    0xf,     0x4003d, 0x7,     0x21,    0x20,    0x3003e,    0x1c,       0x21,
    0x100fd,    0x10038,
};
// glslc -O: full-screen triangle from gl_VertexIndex, with four separate component stores.
static uint32_t fullscreen[] = {
    0x7230203, 0x10000, 0xd000b, 0x2a, 0x0, 0x20011, 0x1, 0x6000b, 0x1, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x0, 0x3000e, 0x0, 0x1, 0x7000f, 0x0, 0x4, 0x6e69616d,
    0x0, 0xd, 0x11, 0x30047, 0xb, 0x2, 0x50048, 0xb, 0x0, 0xb,
    0x0, 0x50048, 0xb, 0x1, 0xb, 0x1, 0x50048, 0xb, 0x2, 0xb,
    0x3, 0x50048, 0xb, 0x3, 0xb, 0x4, 0x40047, 0x11, 0xb, 0x2a,
    0x20013, 0x2, 0x30021, 0x3, 0x2, 0x30016, 0x6, 0x20, 0x40017, 0x7,
    0x6, 0x4, 0x40015, 0x8, 0x20, 0x0, 0x4002b, 0x8, 0x9, 0x1,
    0x4001c, 0xa, 0x6, 0x9, 0x6001e, 0xb, 0x7, 0x6, 0xa, 0xa,
    0x40020, 0xc, 0x3, 0xb, 0x4003b, 0xc, 0xd, 0x3, 0x40015, 0xe,
    0x20, 0x1, 0x4002b, 0xe, 0xf, 0x0, 0x40020, 0x10, 0x1, 0xe,
    0x4003b, 0x10, 0x11, 0x1, 0x4002b, 0xe, 0x13, 0x1, 0x4002b, 0xe,
    0x15, 0x2, 0x4002b, 0x6, 0x18, 0x40000000, 0x4002b, 0x6, 0x1a, 0x3f800000,
    0x4002b, 0x8, 0x1c, 0x0, 0x40020, 0x1d, 0x3, 0x6, 0x4002b, 0x6,
    0x25, 0x0, 0x4002b, 0x8, 0x26, 0x2, 0x4002b, 0x8, 0x28, 0x3,
    0x50036, 0x2, 0x4, 0x0, 0x3, 0x200f8, 0x5, 0x4003d, 0xe, 0x12,
    0x11, 0x500c4, 0xe, 0x14, 0x12, 0x13, 0x500c7, 0xe, 0x16, 0x14,
    0x15, 0x4006f, 0x6, 0x17, 0x16, 0x50085, 0x6, 0x19, 0x17, 0x18,
    0x50083, 0x6, 0x1b, 0x19, 0x1a, 0x60041, 0x1d, 0x1e, 0xd, 0xf,
    0x1c, 0x3003e, 0x1e, 0x1b, 0x500c7, 0xe, 0x20, 0x12, 0x15, 0x4006f,
    0x6, 0x21, 0x20, 0x50085, 0x6, 0x22, 0x21, 0x18, 0x50083, 0x6,
    0x23, 0x22, 0x1a, 0x60041, 0x1d, 0x24, 0xd, 0xf, 0x9, 0x3003e,
    0x24, 0x23, 0x60041, 0x1d, 0x27, 0xd, 0xf, 0x26, 0x3003e, 0x27,
    0x25, 0x60041, 0x1d, 0x29, 0xd, 0xf, 0x28, 0x3003e, 0x29, 0x1a,
    0x100fd, 0x10038,
};

static uint8_t synthetic_bytes[8];
static uint8_t *mapped(uint64_t gpu, uint64_t *avail) {
    if (gpu < 0x1000 || gpu >= 0x1008) {
        *avail = 0;
        return NULL;
    }
    *avail = 4 - gpu % 4; // two virtual pages
    return synthetic_bytes + (gpu - 0x1000);
}

static void check_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        CHECK(0);
        return;
    }
    char line[2048];
    unsigned draws = 0, presents = 0, clears = 0, ends = 0, snapshots = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned tabs = 0;
        for (const char *p = line; *p; p++)
            tabs += *p == '\t';
        CHECK_EQ(tabs, 34);
        if (!strncmp(line, "bank\t", 5)) {
            const char *expect[] = {"5555555555555555", "55555555555555aa", "@2", "@2"};
            CHECK(snapshots < 4 && strstr(line, expect[snapshots]) != NULL);
            snapshots++;
        }
        if (!strncmp(line, "draw\t", 5)) {
            draws++;
            CHECK(strstr(line, "\t20\t1\t") != NULL);
            CHECK(strstr(line, draws == 3 ? "400,0,400,400" : "0,0,400,400") || draws > 3);
        }
        presents += !strncmp(line, "present\t2\t0\t5\t", 14);
        clears += !strncmp(line, "clear\t2", 7);
        ends += !strncmp(line, "end\t", 4);
    }
    fclose(f);
    CHECK_EQ(draws, 5);
    CHECK_EQ(snapshots, 4);
    CHECK_EQ(clears, 1);
    CHECK_EQ(presents, 1);
    CHECK_EQ(ends, 1);
}

static void census(Cpu *c) {
    (void)c;
    VkBinding binds[2] = {{.kind = VKB_UNIFORM_BANK, .binding = 0},
                          {.kind = VKB_UNIFORM_BANK, .bank = 9, .binding = 1}};
    VkShader vs = {.spv = vertex, .nspv = sizeof vertex / 4, .bind = binds, .nbind = 2, .key = "synthetic-vs"};
    VkShader triangle = {.spv = fullscreen, .nspv = sizeof fullscreen / sizeof *fullscreen};
    VkPositionInputs generated = vk_position_inputs(&triangle);
    CHECK(generated.known);
    CHECK_EQ(generated.banks, 0);
    CHECK_EQ(generated.attributes, 0);
    CHECK_EQ(generated.builtins, 1);   // VertexIndex
    vs.nbind = 0;
    CHECK(!vk_position_inputs(&vs).known);   // a valid shader whose binding has no known NVN source
    vs.nbind = 2;
    const unsigned banks[] = {5, 6, 7, 13, 10};
    for (unsigned i = 0; i < sizeof banks / sizeof *banks; i++) {
        binds[0].bank = (uint8_t)banks[i];
        VkPositionInputs p = vk_position_inputs(&vs);
        CHECK(p.known);
        CHECK_EQ(p.banks, 1u << banks[i]);
        CHECK_EQ(p.attributes, 1);
    }
    vs.nspv -= 3; // truncated module
    CHECK(!vk_position_inputs(&vs).known);
    vs.nspv = sizeof vertex / 4;
    binds[0].bank = 5;
    char dir[1024], log[1100], path[1100];
    if (!st_folder("temporal", dir, sizeof dir) || !plat_mkdir_p(dir)) {
        CHECK(0);
        return;
    }
    snprintf(log, sizeof log, "%s/test.log", dir);
    snprintf(path, sizeof path, "%s/test-temporal-facts.tsv", dir);
    vk_temporal_start(log, 0, 600);
    CHECK(!vk_temporal_active && !vk_temporal_first);
    FILE *f = fopen(path, "rb");
    CHECK(!f);
    if (f) fclose(f);
    vk_temporal_start(log, 2, 600);
    CHECK(!vk_temporal_active);
    vk_temporal_present(&(GfxPresent){.frame = 1, .texview = 4});
    if (!vk_temporal_active) {
        CHECK(0);
        return;
    }
    VkNvnState saved = g_st;
    const GfxHost host = {.gpu_to_host = mapped};
    gfx_host_set(&host);
    memset(synthetic_bytes, 0x55, sizeof synthetic_bytes);
    g_st = (VkNvnState){.zt = 2};
    g_st.ubo[0][2] = (VkRange){0x1000, sizeof synthetic_bytes};
    VkTexView depth = {.depth = 1}, color = {0};
    VkRec r = {.width = 800,
               .height = 400,
               .layers = 1,
               .depth = &depth,
               .nvp = 1,
               .scissor_count = 1,
               .recorded_viewports = {{0, 0, 400, 400, 0, 1}},
               .recorded_scissors = {{{0, 0}, {800, 400}}}};
    VkShader fs = {.key = "synthetic-fs"};
    VkPipe pipe = {.stage = {&vs, &fs}};
    VkGfxKey key = {.depth_fmt = 129};
    Draw d = {.count = 3, .instances = 1};
    vk_temporal_clear(2, (VkClearRect){{{0, 0}, {800, 400}}, 0, 1}, 1);
    vk_temporal_draw(&r, &pipe, &key, &d, 1);
    synthetic_bytes[7] = 0xaa;
    g_st.nrt = 1, g_st.rt[0] = 3, r.color[0] = &color, key.color_fmt[0] = 97;
    vk_temporal_draw(&r, &pipe, &key, &d, 2);
    r.recorded_viewports[0].x = 400;
    vk_temporal_draw(&r, &pipe, &key, &d, 2);
    fs.game_composite = 1, r.depth = NULL, g_st.zt = 0, g_st.rt[0] = 4, key.depth_fmt = 0;
    vk_temporal_draw(&r, &pipe, &key, &d, 3);
    fs.game_composite = 0, r.depth = &depth, g_st.zt = 2, key.depth_fmt = 129;
    vk_temporal_draw(&r, &pipe, &key, &d, 4);
    vk_temporal_present(&(GfxPresent){.frame = 2, .texview = 4});
    vk_temporal_stop();
    g_st = saved;
    gfx_host_set(NULL);
    check_file(path);

    // The frame count closes the file by itself, and a bound range above the copy limit is reported unknown.
    g_st = (VkNvnState){.zt = 2};
    g_st.ubo[0][2] = (VkRange){0x1000, 0x4000};
    vk_temporal_start(log, 1, 2);
    CHECK(vk_temporal_active && vk_temporal_first == 1);
    vk_temporal_draw(&r, &pipe, &key, &d, 1);
    vk_temporal_present(&(GfxPresent){.frame = 1, .texview = 4});
    CHECK(vk_temporal_active);
    vk_temporal_present(&(GfxPresent){.frame = 2, .texview = 4});
    CHECK(!vk_temporal_active && !vk_temporal_first);
    g_st = saved;
    f = fopen(path, "rb");
    CHECK(f != NULL);
    unsigned oversize = 0, ends = 0;
    char line[2048];
    while (f && fgets(line, sizeof line, f)) {
        oversize += strstr(line, "\t16384\tunknown") != NULL;
        ends += !strncmp(line, "end\t", 4);
    }
    if (f) fclose(f);
    CHECK_EQ(oversize, 1);
    CHECK_EQ(ends, 1);
}
const SelfTest st_vk_temporal[] = {{"gfx-vk-temporal-facts", NULL, census}, {NULL, NULL, NULL}};
