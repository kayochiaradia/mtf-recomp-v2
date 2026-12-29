// DLSS 5's NGX side over a fake driver: every parameter the model is made and run with, by name and type. The two
// compute passes are checked in the game (docs/dev/reference/neural-rendering.md#checking-it-without-the-model).
#include <stdio.h>
#include <string.h>

#include "selftest.h"
#include "vk/vk_neural.h"

typedef struct { char key[48], type; union { unsigned u; float f; void *p; } v; } Entry;
static Entry g_e[64];
static unsigned g_n;
static int g_feature, g_runs;
static NgxResult g_answer;

static Entry *set(const char *key, char type) {
    unsigned i = 0;
    while (i < g_n && strcmp(g_e[i].key, key)) i++;
    if (i == g_n) { CHECK(g_n < 64); g_n++; }
    snprintf(g_e[i].key, sizeof g_e[i].key, "%s", key);   // a copy, as NGX makes: the caller's text may go
    g_e[i].type = type;
    return &g_e[i];
}
static void set_u(NgxParams *p, const char *k, unsigned v) { (void)p; set(k, 'u')->v.u = v; }
static void set_f(NgxParams *p, const char *k, float v) { (void)p; set(k, 'f')->v.f = v; }
static void set_p(NgxParams *p, const char *k, void *v) { (void)p; set(k, 'p')->v.p = v; }
#define METHOD(fn) ((void (*)(void))fn)
static void (*const methods[17])(void) = {[NGX_SU] = METHOD(set_u), [NGX_SF] = METHOD(set_f), [NGX_SP] = METHOD(set_p)};
static NgxParams g_params = {methods};

static const Entry *got(const char *key, char type) {
    static const Entry none;
    for (unsigned i = 0; i < g_n; i++)
        if (!strcmp(g_e[i].key, key) && g_e[i].type == type) return &g_e[i];
    rt_say("selftest: vk-neural: %s was not set as '%c'", key, type);
    CHECK(0);
    return &none;
}
static NgxResult capabilities(NgxParams **out) { *out = g_answer == NGX_SUCCESS ? &g_params : NULL; return g_answer; }
static NgxResult create(VkCommandBuffer cb, int feature, NgxParams *p, NgxHandle **h) {
    (void)cb;
    CHECK(p == &g_params);
    g_feature = feature, *h = (NgxHandle *)&g_feature;
    return NGX_SUCCESS;
}
static NgxResult evaluate(VkCommandBuffer cb, const NgxHandle *h, const NgxParams *p, void *callback) {
    (void)cb;
    CHECK(h == (const NgxHandle *)&g_feature && p == &g_params && !callback);
    g_runs++;
    return NGX_SUCCESS;
}

static void t_neural(Cpu *c) {
    (void)c;
    VkExtent2D s = vk_neural_size((VkExtent2D){2560, 1440}, 65);
    CHECK(s.width == 1664 && s.height == 936);
    s = vk_neural_size((VkExtent2D){2560, 1440}, 100);
    CHECK(s.width == 2560 && s.height == 1440);
    s = vk_neural_size((VkExtent2D){1366, 768}, 25);
    CHECK(s.width == 344 && s.height == 192);

    NgxApi api = {.capabilities = capabilities, .create = create, .evaluate = evaluate};
    NeuralMake make = {{1664, 936}, 2, 162, 122, 114, 74, 1};
    NgxParams *p = NULL;
    NgxHandle *h = NULL;
    g_n = 0, g_feature = 0, g_runs = 0, g_answer = 0xbad00001;
    CHECK_EQ(vk_neural_ngx_make(&api, VK_NULL_HANDLE, &make, &p, &h), 0xbad00001);
    CHECK(!p && !h && !g_feature);   // refused: nothing made
    g_answer = NGX_SUCCESS;
    CHECK_EQ(vk_neural_ngx_make(&api, VK_NULL_HANDLE, &make, &p, &h), NGX_SUCCESS);
    CHECK_EQ(g_feature, 18);
    static const struct { const char *key; unsigned v; } U[] = {
        {"DLSSNR.Enabled", 1}, {"DLSSNR.Width", 1664}, {"DLSSNR.Height", 936}, {"CreationNodeMask", 1},
        {"VisibilityNodeMask", 1}, {"DLSSNR.Hint.Render.Preset", 0}, {"DLSSNR.Style", 2}, {"DLSSNR.UseAutoMask", 1},
        {"DLSSNR.UICorrection", 0}};
    for (unsigned i = 0; i < sizeof U / sizeof *U; i++) CHECK_EQ(got(U[i].key, 'u')->v.u, U[i].v);
    CHECK(got("DLSSNR.Intensity", 'f')->v.f == 1.62f && got("DLSSNR.LocalStructureStrength", 'f')->v.f == 1.22f);
    CHECK(got("DLSSNR.LocalToneStrength", 'f')->v.f == 1.14f && got("DLSSNR.SkinStructureStrength", 'f')->v.f == 0.74f);

    NgxImage images[NEURAL_IMAGES] = {{.width = 1664, .height = 936}, {.width = 1664, .height = 936},
                                      {.width = 1664, .height = 936}, {.width = 1664, .height = 936, .writable = true}};
    for (int reset = 1; reset >= 0; reset--) {
        CHECK_EQ(vk_neural_ngx_run(&api, VK_NULL_HANDLE, p, h, images, reset), NGX_SUCCESS);
        CHECK_EQ(got("DLSSNR.Reset", 'u')->v.u, reset);
    }
    CHECK_EQ(g_runs, 2);
    static const char *const names[] = {"Color", "Depth", "MVec", "Output"};
    for (unsigned i = 0; i < NEURAL_IMAGES; i++) {
        char key[48];
        snprintf(key, sizeof key, "DLSSNR.%s", names[i]);
        CHECK(got(key, 'p')->v.p == &images[i]);
        snprintf(key, sizeof key, "DLSSNR.%sSubrectBaseX", names[i]);
        CHECK_EQ(got(key, 'u')->v.u, 0);
        snprintf(key, sizeof key, "DLSSNR.%sSubrectBaseY", names[i]);
        CHECK_EQ(got(key, 'u')->v.u, 0);
        snprintf(key, sizeof key, "DLSSNR.%sSubrectWidth", names[i]);
        CHECK_EQ(got(key, 'u')->v.u, 1664);
        snprintf(key, sizeof key, "DLSSNR.%sSubrectHeight", names[i]);
        CHECK_EQ(got(key, 'u')->v.u, 936);
    }
    CHECK_EQ(got("DLSSNR.DepthInverted", 'u')->v.u, 0);
    CHECK(got("DLSSNR.MVecScaleX", 'f')->v.f == 1 && got("DLSSNR.MVecScaleY", 'f')->v.f == 1);
}

const SelfTest st_vk_neural[] = {{"gfx-vk-neural", NULL, t_neural}, {NULL, NULL, NULL}};
