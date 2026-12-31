// The scene producer (plano-28 lot B) on synthetic frames shaped like the game's, without a GPU: the composite chain
// learned, the view opened and ended, the camera taken by the c5 rule or refused with its reason, each draw's jitter
// class, the phase sequence and the cuts; the reduced view's scissors and camera size (vk_scale.c, gfx-vk-scale-maths).
// doc: docs/dev/reference/vk-backend.md#how-to-test-it
#include <math.h>
#include <string.h>

#include "base/cfg.h"
#include "base/step_rate.h"
#include "nvn/gfx_backend.h"
#include "nvn/nvn.h"
#include "selftest.h"
#include "test_vk_scene_spv.h"
#include "vk/vk_scene.h"
#include "vk/vk_objects.h"
#include "vk/vk_court.h"
#include "vk/vk_scale.h"

enum { W = 400, H = 200 };
enum { CAMERA = 0, CROWD = 0x400, RECT = 0x800, HUD = 0xc00, SHADOW = 0x1000, BANKS = 0x1400 };
static const uint64_t BASE = 0x7000000;
static uint8_t memory[BANKS];
static unsigned translations;

static uint8_t *mapped(uint64_t gpu, uint64_t *avail) {
    translations++;
    if (gpu < BASE || gpu >= BASE + sizeof memory) {
        *avail = 0;
        return NULL;
    }
    *avail = BASE + sizeof memory - gpu;
    return memory + (gpu - BASE);
}

// A right-handed pinhole camera block as the game lays out c5: view-projection at 0, view rows at 0x90, projection at
// 0x130; depth -1..1 (near-is-minus-w), LESS with a clear of 1, an infinite far plane.
static void camera_block(float data[256], const double eye[3], double yaw) {
    double v[4][4] = {{cos(yaw), 0, sin(yaw), 0}, {0, 1, 0, 0}, {-sin(yaw), 0, cos(yaw), 0}, {0, 0, 0, 1}};
    const double focal = 1.5, near_z = 0.1, offset = -2 * near_z;   // infinite far, -1..1
    double p[4][4] = {{focal * H / W, 0, 0, 0}, {0, focal, 0, 0}, {0, 0, -1, offset}, {0, 0, -1, 0}};
    memset(data, 0, 256 * sizeof(float));
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) v[i][3] -= v[i][j] * eye[j];
        for (int j = 0; j < 4; j++) data[0x90 / 4 + i * 4 + j] = (float)v[i][j];
    }
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double vp = 0;
            for (int k = 0; k < 4; k++) vp += p[i][k] * v[k][j];
            data[i * 4 + j] = (float)vp;
            data[0x130 / 4 + i * 4 + j] = (float)p[i][j];
        }
}

static void pose(const double eye[3], double yaw) {
    float block[256];
    camera_block(block, eye, yaw);
    memcpy(memory + CAMERA, block, sizeof block);
    memcpy(memory + CROWD, block, 64);   // the crowd's c13 holds the same view-projection (rendering.md)
}

typedef struct {
    VkTexView S, D2, G, L, B, T, Win;
    VkBinding c5, c13, c6, c10;
    VkShader cam5, cam13, cam6, rect, free_vs, gs, fs, composite, copier;
    VkPipe camera, crowd, hud, quad, full, geometry, final, copy;
    VkRec r;
    VkGfxKey k;
} Scene;

static VkTexView target(uintptr_t id, VkFormat f, int depth) {
    return (VkTexView){.image = (VkImage)id, .view = (VkImageView)(id + 1), .format = f, .width = W, .height = H,
                       .layers = 1, .levels = 1, .samples = 1, .depth = (uint8_t)depth,
                       .aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT};
}

static void setup(Scene *s) {
    memset(s, 0, sizeof *s);
    s->S = target(0x100, VK_FORMAT_D24_UNORM_S8_UINT, 1), s->D2 = target(0x200, VK_FORMAT_D32_SFLOAT, 1);
    s->G = target(0x300, VK_FORMAT_R8G8B8A8_UNORM, 0), s->L = target(0x400, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 0);
    s->B = target(0x500, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 0), s->T = target(0x600, VK_FORMAT_R8G8B8A8_UNORM, 0);
    s->Win = target(0x700, VK_FORMAT_R8G8B8A8_UNORM, 0);
    s->c5 = (VkBinding){.kind = VKB_UNIFORM_BANK, .bank = 5}, s->c13 = (VkBinding){.kind = VKB_UNIFORM_BANK, .bank = 13};
    s->c6 = (VkBinding){.kind = VKB_UNIFORM_BANK, .bank = 6}, s->c10 = (VkBinding){.kind = VKB_UNIFORM_BANK, .bank = 10};
    s->cam5 = (VkShader){.spv = (uint32_t *)CAM_VS, .nspv = sizeof CAM_VS / 4, .bind = &s->c5, .nbind = 1};
    s->cam13 = s->cam5, s->cam13.bind = &s->c13;
    s->cam6 = s->cam5, s->cam6.bind = &s->c6;
    s->rect = (VkShader){.spv = (uint32_t *)RECT_VS, .nspv = sizeof RECT_VS / 4, .bind = &s->c10, .nbind = 1};
    s->free_vs = (VkShader){.spv = (uint32_t *)FREE_VS, .nspv = sizeof FREE_VS / 4};
    s->composite.game_composite = 1;
    s->copier.scene_copy = 1;
    s->camera = (VkPipe){.stage = {&s->cam5, &s->fs}};
    s->crowd = (VkPipe){.stage = {&s->cam13, &s->fs}};
    s->hud = (VkPipe){.stage = {&s->cam6, &s->fs}};
    s->quad = (VkPipe){.stage = {&s->rect, &s->fs}};
    s->full = (VkPipe){.stage = {&s->free_vs, &s->fs}};
    s->geometry = (VkPipe){.stage = {&s->free_vs, &s->fs, &s->gs}};
    s->final = (VkPipe){.stage = {&s->free_vs, &s->composite}};
    s->copy = (VkPipe){.stage = {&s->free_vs, &s->copier}};
    s->r = (VkRec){.width = W, .height = H, .layers = 1};
    s->k = (VkGfxKey){.depth_minus_one = 1};
}

// One draw as the replay sees it: where its vertex program's bank is (when it has one), targets, depth state, sampled
// images. Returns 1 when the draw was jittered (its viewport moved); the view's end is evaluated as draw() does.
static int draw(Scene *s, VkPipe *p, uint32_t at, VkTexView *color, VkTexView *depth, int test, int write, VkTexView *a,
                VkTexView *b) {
    memset(g_st.ubo, 0, sizeof g_st.ubo);
    if (p->stage[0]->nbind) {
        unsigned bank = p->stage[0]->bind[0].bank;
        g_st.ubo[0][bank - 3] = (VkRange){BASE + at, bank == 5 ? 0x400 : 0x100};
    }
    memset(g_st.ds, 0, sizeof g_st.ds);
    g_st.ds[0] = (uint8_t)(test | write << 1 | 2 << 4);   // NVN LESS
    memset(s->r.color, 0, sizeof s->r.color);
    s->r.color[0] = color, s->r.depth = depth, s->r.nvp = 1;
    s->r.vp[0] = (VkViewport){0, H, W, -H, 0, 1};   // the game's upper-left origin, flipped by viewports()
    vk_scene_bind();
    if (a) vk_scene_sample(a);
    if (b) vk_scene_sample(b);
    if (vk_scene_draw(&s->r, p, &s->k) > 0) vk_scene_evaluate(&s->r);
    return s->r.vp[0].x != 0 || s->r.vp[0].y != H;
}

typedef struct {
    unsigned calls, jittered_mask;
    SceneEval last;
    SceneFrame frame;
    TemporalCamera previous;
    int take;
} Seen;
static Seen seen;
static int fake_gpu(VkRec *r, const SceneEval *e) {
    (void)r;
    seen.calls++, seen.last = *e, seen.frame = *e->frame;
    if (e->previous) seen.previous = *e->previous;
    return seen.take;
}

enum { NO_CLEAR = 1, NO_CAMERA = 2, RETIRE = 4, UNRELATED = 8, LIGHT = 16, REPLACE = 32, OTHER_VIEW = 64, COPY = 128 };
// A frame shaped like the court's (docs/dev/game/rendering.md#frame-structure); returns which draws were jittered,
// one bit each in drawing order: shadow, crowd, camera, geometry, quad, full, transparent, bloom, tone, composite, hud.
static unsigned frame(Scene *s, unsigned flags) {
    unsigned j = 0, n = 0;
    if (!(flags & NO_CLEAR)) vk_scene_clear(s->S.image, 1);
    j |= (unsigned)draw(s, &s->camera, SHADOW, NULL, &s->D2, 1, 1, NULL, NULL) << n++;
    j |= (unsigned)draw(s, &s->crowd, CROWD, &s->G, &s->S, 1, 1, NULL, NULL) << n++;
    if (flags & NO_CAMERA) j |= (unsigned)draw(s, &s->crowd, CROWD, &s->G, &s->S, 1, 1, NULL, NULL) << n++;
    else j |= (unsigned)draw(s, &s->camera, CAMERA, &s->G, &s->S, 1, 1, NULL, NULL) << n++;
    if (flags & RETIRE) vk_scene_retired(s->S.image);
    if (flags & UNRELATED) vk_scene_retired(s->D2.image);
    j |= (unsigned)draw(s, &s->geometry, 0, &s->G, &s->S, 1, 1, NULL, NULL) << n++;
    j |= (unsigned)draw(s, &s->quad, RECT, &s->L, &s->S, 0, 0, &s->G, NULL) << n++;
    j |= (unsigned)draw(s, &s->full, 0, &s->L, &s->S, 1, 0, &s->G, NULL) << n++;
    j |= (unsigned)draw(s, &s->camera, CAMERA, &s->L, &s->S, 1, 0, NULL, NULL) << n++;
    j |= (unsigned)draw(s, &s->full, 0, &s->B, NULL, 0, 0, &s->L, NULL) << n++;
    if (flags & (LIGHT | REPLACE | OTHER_VIEW | COPY)) {
        VkTexView target = s->L;
        if (flags & OTHER_VIEW) target.view = (VkImageView)0x402;
        s->k.blend_enable = !(flags & COPY);
        s->k.blend[0][0] = 2;   // ONE
        s->k.blend[0][1] = flags & REPLACE ? 1 : 5;   // ZERO or SRC_ALPHA
        s->k.blend[0][4] = 1;   // ADD
        draw(s, &s->full, 0, &target, NULL, 0, 0, &s->B, NULL);
        s->k.blend_enable = 0;
    }
    j |= (unsigned)draw(s, &s->full, 0, &s->T, NULL, 0, 0, &s->L, &s->B) << n++;
    j |= (unsigned)draw(s, &s->final, 0, &s->Win, NULL, 0, 0, &s->T, NULL) << n++;
    j |= (unsigned)draw(s, &s->hud, HUD, &s->Win, &s->S, 1, 1, NULL, NULL) << n++;
    vk_scene_present();
    return j;
}
enum { CROWD_J = 1 << 1, CAMERA_J = 1 << 2, GEOMETRY_J = 1 << 3, TRANSPARENT_J = 1 << 6 };

// One view of split screen: every view draws into the same images and has its own post-processing and composite.
// Returns bit 0: its solid was jittered, 1: its transparent draw after the game's copy of the colour was,
// 2: the composite may leave the game's anti-aliasing out.
static unsigned split_view(Scene *s, int camera) {
    vk_scene_clear(s->S.image, 1);
    unsigned out = (unsigned)draw(s, camera ? &s->camera : &s->crowd, camera ? CAMERA : CROWD, &s->L, &s->S, 1, 1, NULL, NULL);
    draw(s, &s->copy, 0, &s->B, NULL, 0, 0, &s->L, NULL);
    out |= (unsigned)draw(s, &s->camera, CAMERA, &s->L, &s->S, 1, 0, &s->B, NULL) << 1;
    draw(s, &s->full, 0, &s->B, NULL, 0, 0, &s->L, NULL);
    draw(s, &s->full, 0, &s->T, NULL, 0, 0, &s->L, &s->B);
    out |= (unsigned)vk_scene_resolved() << 2;   // the composite's pipeline is chosen before the draw
    draw(s, &s->final, 0, &s->Win, NULL, 0, 0, &s->T, NULL);
    return out;
}

// Two cameras in one frame: each view has its own token, history, phase and cut, and its own answer for the composite.
static void split_screen(Scene *s) {
    const double one[3] = {0, 3, 10}, other[3] = {0, 3, -10};
    pose(one, 0);
    frame(s, 0);
    vk_scene_present();   // no scene: any history of the test before is gone
    frame(s, 0);
    unsigned first[2] = {0}, calls = seen.calls;
    uint64_t token[2];
    for (int f = 0; f < 4; f++) {
        for (int v = 0; v < 2; v++) {
            pose(v ? other : one, v ? 3.14159 : 0);
            first[v] = split_view(s, 1);
            CHECK_EQ(seen.calls, ++calls);
            token[v] = seen.last.camera_token;
            CHECK_EQ(seen.frame.index, (unsigned)v);
            CHECK_EQ(vk_scene_view_index(token[v]), (unsigned)v);
            CHECK_EQ(first[v], f ? 7u : 4u);   // the copy ends nothing: the draw after it is jittered too
            CHECK_EQ(seen.last.cut, f ? VIEW_CONTINUOUS : VIEW_FIRST_AFTER_CUT);
            if (f) CHECK_EQ(seen.frame.phase_index, (uint32_t)(f - 1));
            if (f) CHECK(fabs(seen.previous.eye[2] - (v ? -10 : 10)) < 1e-4);   // its own last camera, not the other's
        }
        CHECK(token[0] != token[1]);
        vk_scene_present();
        CHECK(vk_scene_present_resolved());
    }
    // The second view loses its camera: only its composite keeps the game's anti-aliasing, the first one goes on.
    pose(one, 0);
    CHECK_EQ(split_view(s, 1), 7);
    CHECK_EQ(split_view(s, 0) & 4, 0);
    vk_scene_present();
    CHECK(!vk_scene_present_resolved());
    CHECK_EQ(split_view(s, 1), 7);
    CHECK_EQ(seen.last.cut, VIEW_CONTINUOUS);
    pose(other, 3.14159);
    CHECK_EQ(split_view(s, 1), 4);
    CHECK_EQ(seen.last.cut, VIEW_FIRST_AFTER_CUT);
    // A portrait drawn with S into the window after the last composite opens nothing.
    uint64_t views = vk_scene_counts().views;
    vk_scene_clear(s->S.image, 1);
    CHECK_EQ(draw(s, &s->camera, CAMERA, &s->Win, &s->S, 1, 1, NULL, NULL), 0);
    CHECK_EQ(vk_scene_counts().views, views);
    vk_scene_present();
    // One of its images retired between the views: nothing more opens in that frame.
    pose(one, 0);
    split_view(s, 1);
    vk_scene_retired(s->S.image);
    views = vk_scene_counts().views;
    CHECK_EQ(split_view(s, 1), 0);
    CHECK_EQ(vk_scene_counts().views, views);
    vk_scene_present();
}

// The descriptor already resolved the host bytes. A second read of the same draw must not translate
// them again. The following draw can reuse the address with a different mapping.
static void bound_bank(void) {
    uint8_t bytes[16], bound[16] = {7, 3, 11, 19, 31, 41, 55, 69};
    VkSpan span = {.host = bound, .avail = sizeof bound};
    g_st.ubo[0][2] = (VkRange){BASE + CAMERA, 12};
    vk_scene_bind();
    vk_scene_vertex_bank(5, &span);
    translations = 0;
    size_t n = sizeof bytes;
    const uint8_t *data = vk_scene_bank(5, 2, bytes, &n);
    CHECK_EQ(n, 10);
    CHECK(data == bound + 2);
    CHECK(data && !memcmp(data, bound + 2, 10));
    n = 4;
    CHECK(vk_scene_bank(5, 0, bytes, &n) == bound);
    CHECK_EQ(n, 4);
    CHECK_EQ(translations, 0);
    n = 4;
    CHECK(!vk_scene_bank(5, 12, bytes, &n));
    CHECK_EQ(n, 0);
    vk_scene_bind();
    n = 4;
    CHECK(vk_scene_bank(5, 0, bytes, &n) == bytes);
    CHECK(!memcmp(bytes, memory + CAMERA, 4));
    CHECK_EQ(translations, 1);
    span.avail = 2;   // only a prefix is contiguous, preserve the paged read
    vk_scene_vertex_bank(5, &span);
    n = 5;
    CHECK(vk_scene_bank(5, 2, bytes, &n) == bytes);
    CHECK_EQ(n, 5);
    CHECK(!memcmp(bytes, memory + CAMERA + 2, 5));
    CHECK_EQ(translations, 2);
    vk_scene_bind();
}

static void recognition(Cpu *c) {
    (void)c;
    static Scene s;
    setup(&s);
    VkNvnState saved = g_st;
    VkBool32 clip = g_vk.caps.depth_clip_control;
    float bounds[2];
    memcpy(bounds, g_vk.caps.limits.viewportBoundsRange, sizeof bounds);
    g_vk.caps.limits.viewportBoundsRange[0] = -65536;
    g_vk.caps.limits.viewportBoundsRange[1] = 65535;
    g_vk.caps.depth_clip_control = 1;
    gfx_host_set(&(GfxHost){.gpu_to_host = mapped});
    const double eye[3] = {0, 3, 10};
    pose(eye, 0);
    bound_bank();
    float block[64] = {0};   // the HUD's orthographic matrix and the shadow camera: no scene camera
    block[0] = block[5] = 0.01f, block[10] = -0.1f, block[15] = 1;
    memcpy(memory + HUD, block, sizeof block);
    camera_block((float *)(memory + SHADOW), (double[3]){5, 20, 5}, 1);
    memset(memory + RECT, 0, 64);
    ((float *)(memory + RECT))[4] = -1, ((float *)(memory + RECT))[6] = 0.5f;

    cfg_set("temporal-inputs", "camera", "scene self-test");
    vk_scene_start();
    vk_scene_test_gpu(fake_gpu);
    CHECK(vk_scene_on);
    seen = (Seen){0};

    // 1: nothing learned yet: no view; the composite chain names L and S for the next frame
    CHECK_EQ(frame(&s, 0), 0);
    CHECK_EQ(vk_scene_counts().views, 0);
    // 2: the view, its camera from the first c5 draw (the crowd's c13 comes first), no consumer: nothing jittered
    CHECK_EQ(frame(&s, 0), 0);
    SceneCounts n = vk_scene_counts();
    CHECK_EQ(n.views, 1);
    CHECK_EQ(seen.calls, 1);
    CHECK(seen.frame.color.image == s.L.image && seen.frame.depth.image == s.S.image);
    CHECK_EQ(seen.frame.camera_state, SCENE_CAMERA_OK);
    CHECK(seen.frame.viewport.height == -H);   // the host's sign after the window-origin flip
    CHECK(fabs(seen.frame.camera.eye[1] - 3) < 1e-4 && fabs(seen.frame.camera.eye[2] - 10) < 1e-4);
    CHECK_EQ(seen.frame.depth_state.compare, CAMERA_LESS);
    CHECK_EQ(seen.frame.depth_state.clip_minus_one, 1);
    CHECK(seen.frame.clear == 1);
    CHECK_EQ(seen.last.cut, VIEW_FIRST_AFTER_CUT);
    CHECK(seen.last.previous == NULL);
    CHECK_EQ(n.draws[SCENE_NO_JITTER_FRAME], 6);   // crowd, camera, geometry, quad, full, transparent
    uint64_t token = seen.last.camera_token;
    CHECK(token != 0);

    // 3: a consumer appears: this frame is not jittered yet (no frame taken before), its history starts here
    vk_scene_test_consumer(1);
    seen.take = 1;
    CHECK_EQ(frame(&s, 0), 0);
    CHECK_EQ(seen.calls, 2);
    CHECK_EQ(seen.last.cut, VIEW_FIRST_AFTER_CUT);
    CHECK(seen.last.previous != NULL);   // vectors still use the camera of frame 2
    // 4, 5: jittered: every camera-projected or unknown draw on S inside the view; never the shadow, the screen-space
    // quad and full-screen pass, the post-processing, the composite or the HUD drawn on S after the view's end
    unsigned expect = CROWD_J | CAMERA_J | GEOMETRY_J | TRANSPARENT_J;
    CHECK_EQ(frame(&s, 0), expect);
    CHECK_EQ(seen.last.cut, VIEW_CONTINUOUS);
    CHECK(seen.frame.jittered && seen.frame.phase_index == 0 && seen.frame.phase_count == 16);
    CameraJitter j0 = seen.frame.jitter;
    CHECK(fabsf(j0.pixels[0]) <= 0.5f && fabsf(j0.pixels[1]) <= 0.5f && (j0.pixels[0] != 0 || j0.pixels[1] != 0));
    CHECK_EQ(frame(&s, 0), expect);
    CHECK_EQ(seen.frame.phase_index, 1);
    CHECK(seen.frame.jitter.pixels[0] != j0.pixels[0] || seen.frame.jitter.pixels[1] != j0.pixels[1]);
    CHECK_EQ(seen.last.camera_token, token);
    n = vk_scene_counts();
    CHECK_EQ(n.draws[SCENE_SCREEN_SPACE], 4);   // two frames: the lighting quad and the full-screen pass
    CHECK_EQ(n.vp_mismatch, 0);                  // the crowd's c13 matrix is c5's
    // 6: a small move continues; 7: the camera turns away: a cut, no previous camera, the phase starts again
    pose((double[3]){0.05, 3, 10}, 0.01);
    CHECK_EQ(frame(&s, 0), expect);
    CHECK_EQ(seen.last.cut, VIEW_CONTINUOUS);
    CHECK_EQ(seen.frame.phase_index, 2);
    pose(eye, 2.5);
    CHECK_EQ(frame(&s, 0), expect);
    CHECK_EQ(seen.last.cut, VIEW_FIRST_AFTER_CUT);
    CHECK(seen.last.previous == NULL);
    CHECK_EQ(vk_scene_counts().cuts, 1);
    CHECK_EQ(frame(&s, 0), expect);
    CHECK_EQ(seen.last.cut, VIEW_CONTINUOUS);
    CHECK_EQ(seen.frame.phase_index, 0);
    CHECK(seen.frame.jitter.pixels[0] == j0.pixels[0] && seen.frame.jitter.pixels[1] == j0.pixels[1]);

    // Refusals: no depth clear, no c5 draw, a texture retired in the view.
    // Each frame keeps the game's picture (no evaluation) and the next frame is not jittered.
    unsigned calls = seen.calls;
    CHECK_EQ(frame(&s, NO_CLEAR), 0);
    CHECK_EQ(seen.calls, calls);
    CHECK_EQ(frame(&s, NO_CAMERA), 0);
    CHECK_EQ(seen.calls, calls);
    g_vk.caps.depth_clip_control = 0;   // the shader still produces the same window depth
    CHECK_EQ(frame(&s, 0), 0);
    calls++;
    CHECK_EQ(seen.calls, calls);
    CHECK_EQ(seen.last.cut, VIEW_FIRST_AFTER_CUT);
    g_vk.caps.depth_clip_control = 1;
    CHECK_EQ(frame(&s, RETIRE), (1u << 1) | (1u << 2));   // crowd and camera precede retirement
    CHECK_EQ(seen.calls, calls);
    n = vk_scene_counts();
    CHECK_EQ(n.camera[SCENE_NO_CLEAR], 1);
    CHECK_EQ(n.camera[SCENE_NO_C5_WRITER], 1);
    CHECK_EQ(n.abandoned, 1);
    CHECK_EQ(frame(&s, 0), 0);   // the retired frame learned nothing: no view
    CHECK_EQ(seen.calls, calls);
    CHECK_EQ(frame(&s, 0), 0);   // learned again: a view, a new history (the frame before was not taken)
    CHECK_EQ(seen.calls, calls + 1);
    CHECK_EQ(seen.last.cut, VIEW_FIRST_AFTER_CUT);
    CHECK_EQ(frame(&s, 0), expect);

    CHECK_EQ(frame(&s, UNRELATED), expect);
    CHECK_EQ(seen.last.cut, VIEW_CONTINUOUS);
    CHECK_EQ(seen.calls, calls + 3);
    // A depthless lighting overlay keeps the same scene. A fresh write must lose that association.
    CHECK_EQ(frame(&s, LIGHT), expect);
    CHECK_EQ(frame(&s, LIGHT), expect);
    CHECK_EQ(seen.last.cut, VIEW_CONTINUOUS);
    const unsigned replacements[] = {REPLACE, OTHER_VIEW, COPY};
    for (unsigned i = 0; i < sizeof replacements / sizeof *replacements; i++) {
        CHECK_EQ(frame(&s, replacements[i]), expect);
        calls = seen.calls;
        CHECK_EQ(frame(&s, 0), 0);
        CHECK_EQ(seen.calls, calls);
        CHECK_EQ(frame(&s, 0), 0);
        CHECK_EQ(seen.last.cut, VIEW_FIRST_AFTER_CUT);
        CHECK_EQ(frame(&s, 0), expect);
    }
    // Behind the settings menu the game draws no scene, for as long as the menu is open, and a few pictures more once
    // the focus is back. The history survives: the first view after it goes on from the last camera.
    step_rate_focus(0);
    for (int i = 0; i < 300; i++) vk_scene_present();
    CHECK(vk_scene_history_held());
    CHECK(!vk_scene_present_resolved());
    step_rate_focus(1);
    for (int i = 0; i < 5; i++) vk_scene_present();
    CHECK(vk_scene_history_held());
    calls = seen.calls;
    frame(&s, 0);   // the composite chain is learned again
    CHECK_EQ(seen.calls, calls);
    CHECK_EQ(frame(&s, 0), expect);
    CHECK_EQ(seen.last.cut, VIEW_CONTINUOUS);
    CHECK(seen.last.previous != NULL);
    CHECK(!vk_scene_history_held());
    // The camera moved meanwhile: a cut like any other. No scene for 60 pictures after the menu: a new history.
    step_rate_focus(0);
    vk_scene_present();
    step_rate_focus(1);
    pose(eye, 0);
    frame(&s, 0);
    frame(&s, 0);
    CHECK_EQ(seen.last.cut, VIEW_FIRST_AFTER_CUT);
    step_rate_focus(0);
    vk_scene_present();
    step_rate_focus(1);
    for (int i = 0; i < 61; i++) vk_scene_present();
    CHECK(!vk_scene_history_held());
    frame(&s, 0);
    CHECK_EQ(frame(&s, 0), 0);
    CHECK_EQ(seen.last.cut, VIEW_FIRST_AFTER_CUT);
    CHECK_EQ(frame(&s, 0), expect);
    // A step without a picture replayed whole before the picture's: its draws are not the frame's view.
    VkJob whole = {.step = 7, .no_picture = 1};
    s.r.job = &whole;
    calls = seen.calls;
    vk_scene_clear(s.S.image, 1);
    CHECK_EQ(draw(&s, &s.camera, CAMERA, &s.G, &s.S, 1, 1, NULL, NULL), 0);
    CHECK_EQ(draw(&s, &s.final, 0, &s.Win, NULL, 0, 0, &s.T, NULL), 0);
    s.r.job = NULL;
    CHECK_EQ(frame(&s, 0), expect);
    CHECK_EQ(seen.calls, calls + 1);
    CHECK_EQ(seen.last.cut, VIEW_CONTINUOUS);
    // A background composite followed by a character preview with the old depth target is not a court.
    uint64_t before = vk_scene_counts().views;
    draw(&s, &s.final, 0, &s.Win, NULL, 0, 0, &s.T, NULL);
    vk_scene_clear(s.S.image, 1);
    CHECK_EQ(draw(&s, &s.camera, CAMERA, &s.Win, &s.S, 1, 1, NULL, NULL), 0);
    CHECK_EQ(vk_scene_counts().views, before);
    vk_scene_present();
    split_screen(&s);
    // An SDR composite with a depth-tested source (e.g. a menu) is not a linear lighting chain.
    vk_scene_present();
    s.L.format = VK_FORMAT_R8G8B8A8_UNORM;
    uint64_t views = vk_scene_counts().views;
    CHECK_EQ(frame(&s, 0), 0);
    CHECK_EQ(frame(&s, 0), 0);
    CHECK_EQ(vk_scene_counts().views, views);
    vk_scene_test_gpu(NULL);
    vk_scene_test_consumer(0);
    vk_scene_stop();
    cfg_set("temporal-inputs", "off", "scene self-test");
    vk_scene_start();
    CHECK(!vk_scene_on);
    vk_scene_stop();
    gfx_host_set(NULL);
    g_vk.caps.depth_clip_control = clip;
    memcpy(g_vk.caps.limits.viewportBoundsRange, bounds, sizeof bounds);
    g_st = saved;
}

// doc: docs/dev/reference/vk-backend.md#court-lines
static void court_lines(Cpu *c) {
    (void)c;
    VkShader vs = {.key = "c56e6fdc940a2bee77ec92224883ad63c8db4a3a51d38e801fdba493e08a47fa"};
    VkShader fs = {.key = "c3c90137250b3ba5092525b3e8f4d38c16e5d7adf771835c9bf6197f7cdc1dcb"};
    VkGfxKey k = {.color_fmt = {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_SNORM,
                                VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R8G8B8A8_UNORM},
                  .depth_fmt = VK_FORMAT_D24_UNORM_S8_UINT, .stencil_fmt = VK_FORMAT_D24_UNORM_S8_UINT,
                  .samples = 1, .sample_mask = 1, .topology_class = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                  .polygon_mode = NVN_POLYGON_MODE_FILL, .channel_mask = UINT32_MAX, .logic_op = NVN_LOGIC_OP_COPY};
    int had_d24s8 = g_vk.caps.d24s8;
    g_vk.caps.d24s8 = 1;
    CHECK_EQ(vk_court_program(&k, &vs, &fs), COURT_STRIPE);
    // A device without D24S8 makes the game's depth D32F_S8 (vk_format_device): the same pipeline, the same markings.
    g_vk.caps.d24s8 = 0;
    CHECK_EQ(vk_court_program(&k, &vs, &fs), 0);
    k.depth_fmt = k.stencil_fmt = VK_FORMAT_D32_SFLOAT_S8_UINT;
    CHECK_EQ(vk_court_program(&k, &vs, &fs), COURT_STRIPE);
    g_vk.caps.d24s8 = 1;
    CHECK_EQ(vk_court_program(&k, &vs, &fs), 0);   // with D24S8 on the device, D32F is not the game's depth
    k.depth_fmt = k.stencil_fmt = VK_FORMAT_D24_UNORM_S8_UINT;
    fs.key[63] = 'a';
    CHECK_EQ(vk_court_program(&k, &vs, &fs), 0);
    strcpy(fs.key, "8386419e0da0f4ec0b5635789e3b45bccac1c0a2f897be7e9d6e0090633fdcfe");
    CHECK_EQ(vk_court_program(&k, &vs, &fs), COURT_TURF);
    k.channel_mask = 7;
    CHECK_EQ(vk_court_program(&k, &vs, &fs), 0);
    k.channel_mask = UINT32_MAX;
    k.blend_enable = 1;
    CHECK_EQ(vk_court_program(&k, &vs, &fs), 0);
    k.blend_enable = 0;
    k.color_fmt[2] = VK_FORMAT_UNDEFINED;
    CHECK_EQ(vk_court_program(&k, &vs, &fs), 0);
    VkRecordedDepth z = {.ds = {0x23}};  // depth test, write, LESS
    Draw d = {.indexed = 1, .mode = NVN_DRAW_PRIMITIVE_TRIANGLES, .count = 330, .instances = 4};
    CHECK(vk_court_mesh(COURT_STRIPE, &d, &z));
    z = (VkRecordedDepth){.ds = {0x27, 0, 0, 0, 0x14, 0, 0x14}};  // keep stencil testing on read-only samples
    CHECK(vk_court_mesh(COURT_STRIPE, &d, &z));
    CHECK(!vk_court_mesh(COURT_TURF, &d, &z));
    d.count = 396;
    CHECK(vk_court_mesh(COURT_TURF, &d, &z));
    d.count = 378;
    CHECK(!vk_court_mesh(COURT_PAINT, &d, &z));
    d.instances = 1;
    CHECK(vk_court_mesh(COURT_PAINT, &d, &z));
    d.ind = 1;
    CHECK(!vk_court_mesh(COURT_PAINT, &d, &z));
    d.ind = 0;
    z.ds[0] = 0x21;
    CHECK(!vk_court_mesh(COURT_PAINT, &d, &z));
    z.ds[0] = 0x53;
    CHECK(!vk_court_mesh(COURT_PAINT, &d, &z));
    // The player and the distant courts can use identical programs, indices and instance counts.
    VkRange saved = g_st.ubo[0][3];
    gfx_host_set(&(GfxHost){.gpu_to_host = mapped});
    vk_scene_bind();
    float model[12] = {1, 0, 0, -0.f, 0, 1, 0, 2, 0, 0, 1, 0}, xz[2];
    memcpy(memory + RECT, model, sizeof model);
    g_st.ubo[0][3] = (VkRange){BASE + RECT, sizeof model};
    CHECK(!vk_court_neighbour(xz));
    model[11] = -20;
    memcpy(memory + RECT, model, sizeof model);
    CHECK(vk_court_neighbour(xz) && xz[0] == 0 && xz[1] == -20);
    model[3] = 10, model[11] = 0;
    memcpy(memory + RECT, model, sizeof model);
    CHECK(vk_court_neighbour(xz) && xz[0] == 10 && xz[1] == 0);
    model[11] = NAN;
    memcpy(memory + RECT, model, sizeof model);
    CHECK(!vk_court_neighbour(xz));
    model[11] = 20;
    memcpy(memory + RECT, model, sizeof model);
    g_st.ubo[0][3].size--;
    CHECK(!vk_court_neighbour(xz));
    g_st.ubo[0][3] = (VkRange){BASE + BANKS - 16, sizeof model};
    CHECK(!vk_court_neighbour(xz));
    g_st.ubo[0][3].addr = 0;
    CHECK(!vk_court_neighbour(xz));
    gfx_host_set(NULL);
    g_st.ubo[0][3] = saved;
    for (int paint = 0; paint <= 1; paint++) {
        VkViewport input = {0.25f, 1440.5f, 2560, -1440, 0, 1};
        VkViewport taps[COURT_SAMPLES];
        double sum_x = 0, sum_y = 0;
        for (int i = 0; i < COURT_SAMPLES; i++) {
            VkViewport v = taps[i] = vk_court_sample(input, i, paint);
            if (!i) CHECK(!memcmp(&v, &input, sizeof v));
            CHECK(v.width == input.width && v.height == input.height && v.minDepth == 0 && v.maxDepth == 1);
            CHECK(fabs(v.x - input.x) < 0.6 && fabs(v.y - input.y) < 0.6);
            for (int j = 0; j < i; j++) CHECK(v.x != taps[j].x && v.y != taps[j].y);
            sum_x += v.x - input.x;
            sum_y += v.y - input.y;
        }
        CHECK(fabs(sum_x) < 0.001 && fabs(sum_y) < 0.001);
    }
    g_vk.caps.d24s8 = had_d24s8;
}

// doc: docs/dev/reference/vk-backend.md#optional-scene-quality
static void ao_camera(Cpu *cpu) {
    SceneFrame view = {.camera_state = SCENE_CAMERA_OK};
    const VkImage depth = (VkImage)(uintptr_t)1;
    view.depth.image = depth;
    view.depth.rect.extent = (VkExtent2D){2560, 1440};
    view.camera.near_at_zero = 1;
    view.camera.near_plane = 0.1;
    view.camera.far_plane = INFINITY;
    view.camera.projection[0][0] = 2.25;
    view.camera.projection[1][1] = 4.0;
    float metrics[4];
    CHECK(vk_scene_ao_metrics(&view, depth, 2560, 1440, metrics));
    CHECK(metrics[0] == 3.f && metrics[1] == 0.5f / 1440 && metrics[2] == 2560 && metrics[3] == 1440);
    CHECK(!vk_scene_ao_metrics(&view, (VkImage)(uintptr_t)2, 2560, 1440, metrics));
    CHECK(metrics[0] == 0 && metrics[1] == 1.f / 1440);
    CHECK(!vk_scene_ao_metrics(&view, depth, 1920, 1080, metrics));
    CHECK(metrics[2] == 1920 && metrics[3] == 1080);
    view.depth.rect.offset.x = 1;
    CHECK(!vk_scene_ao_metrics(&view, depth, 2560, 1440, metrics));
    view.depth.rect.offset.x = 0;
    view.camera.projection[0][2] = 0.1;
    CHECK(!vk_scene_ao_metrics(&view, depth, 2560, 1440, metrics));
    view.camera.projection[0][2] = 0;
    view.camera.projection[1][1] = 2;
    CHECK(!vk_scene_ao_metrics(&view, depth, 2560, 1440, metrics));
    view.camera.projection[1][1] = 4;
    view.camera.far_plane = 1000;
    CHECK(!vk_scene_ao_metrics(&view, depth, 2560, 1440, metrics));
    view.camera.far_plane = INFINITY;
    view.camera.near_at_zero = 0;
    CHECK(!vk_scene_ao_metrics(&view, depth, 2560, 1440, metrics));
    view.camera.near_at_zero = 1;
    view.camera_state = SCENE_NO_C5_WRITER;
    CHECK(!vk_scene_ao_metrics(&view, depth, 2560, 1440, metrics));
}

// ---- gfx-vk-scale-camera: which views may be drawn at a reduced size. The crowd comes before any draw that reads c5,
// so a view without a camera yet is taken; one whose camera is known to be unusable is not. No GPU
static void t_scale_camera(Cpu *c) {
    (void)c;
    VkTexView v[5];
    memset(v, 0, sizeof v);
    static VkRec r;
    memset(&r, 0, sizeof r);
    for (int i = 0; i < 5; i++) {
        v[i].image = (VkImage)(uintptr_t)(0x100 + i);
        v[i].width = 2560, v[i].height = 1440, v[i].layers = 1, v[i].samples = 1;
        if (i < 4) r.color[i] = &v[i];
    }
    r.depth = &v[4];
    SceneFrame f = {.cleared = 1, .render = {1707, 960}, .camera_state = SCENE_NO_C5_WRITER};
    f.color.image = v[2].image, f.color.format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    f.color.rect.extent = (VkExtent2D){2560, 1440};
    CHECK(vk_scale_compatible(&r, &f));
    f.camera_state = SCENE_CAMERA_OK;
    CHECK(vk_scale_compatible(&r, &f));
    f.camera_state = SCENE_NOT_PERSPECTIVE;
    CHECK(!vk_scale_compatible(&r, &f));
    f.camera_state = SCENE_NO_C5_WRITER, f.render = f.color.rect.extent;   // nothing to reduce
    CHECK(!vk_scale_compatible(&r, &f));
    f.render = (VkExtent2D){1707, 960}, v[1].width = 1280;                 // another layout
    CHECK(!vk_scale_compatible(&r, &f));
}

// ---- gfx-vk-scale-maths: the reduced view's arithmetic (vk_scale_rect, vk_scale_inverse), no GPU
static void scale_maths(Cpu *c) {
    (void)c;
    const VkExtent2D out = {2560, 1440}, in = {1707, 960};   // an upscaler's 2/3 at 1440p
    // the whole output is the whole render, and so is a rectangle past its edges on every side
    VkRect2D r = vk_scale_rect((VkRect2D){{0, 0}, {2560, 1440}}, out, in);
    CHECK(r.offset.x == 0 && r.offset.y == 0 && r.extent.width == 1707 && r.extent.height == 960);
    r = vk_scale_rect((VkRect2D){{-100, -5}, {4000, 3000}}, out, in);
    CHECK(r.offset.x == 0 && r.offset.y == 0 && r.extent.width == 1707 && r.extent.height == 960);
    // each edge to the nearest pixel: 1280 is 853.5, rounded up; 1279 is 852.8
    r = vk_scale_rect((VkRect2D){{1280, 1279}, {1, 1}}, out, in);
    CHECK(r.offset.x == 854 && r.offset.y == 853 && r.extent.width == 0 && r.extent.height == 0);
    // an offset near INT32_MAX with a huge extent: the right edge summed in 64 bits, clamped at the render's edge
    r = vk_scale_rect((VkRect2D){{INT32_MAX - 10, 0}, {UINT32_MAX, 10}}, out, in);
    CHECK(r.offset.x == 1707 && r.extent.width == 0 && r.extent.height == 7);
    // neighbours stay neighbours: rows of 37-pixel rectangles cover the render with no gap and no overlap
    int gaps = 0;
    int32_t end = 0;
    for (int32_t x = 0; x < 2560; x += 37) {
        VkRect2D s = vk_scale_rect((VkRect2D){{x, 0}, {37, 1440}}, out, in);
        gaps += s.offset.x != end;
        end = s.offset.x + (int32_t)s.extent.width;
    }
    CHECK_EQ(gaps, 0);
    CHECK_EQ(end, 1707);
    // the same size both ways: every rectangle inside it unchanged
    int same = 1;
    for (int32_t k = 0; k < 2000; k++) {
        VkRect2D a = {{k * 7 % 2500, k * 13 % 1400}, {(uint32_t)(k % 60), (uint32_t)(k % 40)}}, b = vk_scale_rect(a, out, out);
        same &= a.offset.x == b.offset.x && a.offset.y == b.offset.y && a.extent.width == b.extent.width &&
                a.extent.height == b.extent.height;
    }
    CHECK(same);
    // the camera's reciprocal size: the display's becomes the render's; another's (a shadow map, the HUD) stays
    float inv[2] = {1.0f / 2560, 1.0f / 1440};
    CHECK(vk_scale_inverse(inv, out, in));
    CHECK(inv[0] == 1.0f / 1707 && inv[1] == 1.0f / 960);
    float other[2] = {1.0f / 1024, 1.0f / 1440};
    CHECK(!vk_scale_inverse(other, out, in));
    CHECK(other[0] == 1.0f / 1024 && other[1] == 1.0f / 1440);
    // within 1e-5 of the display's (a value the game computed in another order) taken; 3e-5 off refused
    float near[2] = {1.0f / 2560 * (1 + 4e-6f), 1.0f / 1440}, far[2] = {1.0f / 2560 * (1 + 3e-5f), 1.0f / 1440};
    CHECK(vk_scale_inverse(near, out, in) && near[0] == 1.0f / 1707);
    CHECK(!vk_scale_inverse(far, out, in) && far[0] == 1.0f / 2560 * (1 + 3e-5f));
    // a texture's level is lowered by what the view was reduced by; nothing at the output size, above it or without one
    CHECK_EQ(lroundf(vk_scale_bias(out, (VkExtent2D){1280, 720}) * 1000), -1000);
    CHECK_EQ(lroundf(vk_scale_bias(out, in) * 1000), -585);
    CHECK(vk_scale_bias(out, out) == 0 && vk_scale_bias(in, out) == 0);
    CHECK(vk_scale_bias((VkExtent2D){0, 0}, in) == 0 && vk_scale_bias(out, (VkExtent2D){0, 0}) == 0);
}

const SelfTest st_vk_scene[] = {{"gfx-vk-scene-recognition", NULL, recognition},
                                {"gfx-vk-scale-camera", NULL, t_scale_camera},
    {"gfx-vk-scale-maths", NULL, scale_maths},
                                {"gfx-vk-ao-camera", NULL, ao_camera},
                                {"gfx-vk-court-lines", NULL, court_lines}, {NULL, NULL, NULL}};
