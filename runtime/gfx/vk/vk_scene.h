// The scene producer of the temporal inputs (plano-28 lot B): on the replay thread it recognises the frame's 3D scene
// view, copies its camera, jitters its draws for a consumer and evaluates the view before the first post-processing
// read. GTAO can observe the camera alone. With no camera user every hook is a single flag test.
// doc: docs/dev/reference/vk-backend.md#the-scene-producer
#pragma once
#include "temporal/camera.h"
#include "vk_exec.h"
#include "vk_view.h"

extern int vk_scene_on;   // camera observation, set at startup and presentation on the replay thread

enum { SCENE_VIEWS = 4 };   // the most views one frame of the game has (split screen)
typedef enum { SCENE_IDLE, SCENE_OPEN, SCENE_ENDED } ScenePhase;
// Why a frame's view has no camera (no vectors, no evaluation, no jitter in the next frame).
typedef enum {
    SCENE_CAMERA_OK, SCENE_NO_C5_WRITER, SCENE_NO_CLEAR, SCENE_UNREADABLE_BLOCK, SCENE_NOT_PERSPECTIVE,
    SCENE_BAD_VIEWPORT, SCENE_NO_COLOR, SCENE_CAMERA_REASONS
} SceneCamera;
// Why a draw with the scene depth bound inside the view was not jittered.
typedef enum { SCENE_JITTERED, SCENE_SCREEN_SPACE, SCENE_NO_JITTER_FRAME, SCENE_DRAW_REASONS } SceneDraw;

// What the replay saw of the frame's view, for the evaluation and the self-tests.
typedef struct {
    ScenePhase phase;
    unsigned index;                // the view's place among the frame's, in drawing order
    ViewSurface color, depth;      // the scene colour (L) and depth (S) target views, active rectangle included
    VkViewport viewport;           // device viewport 0 of the first scene draw (its height signed: the host's sign)
    float clear;                   // the last depth clear of S in this frame (valid when cleared)
    int cleared;
    SceneCamera camera_state;
    TemporalCamera camera;
    CameraDepth depth_state;
    CameraJitter jitter;           // the offset added to this frame's jittered draws (zero when none)
    int scaled;
    int jittered;                  // a consumer took the previous frame: this frame's scene draws are jittered
    uint32_t phase_index, phase_count;
    uint32_t depth_id;
    VkExtent2D render;
    uint64_t draws[SCENE_DRAW_REASONS];
} SceneFrame;

typedef struct {
    uint64_t frames, views, evaluated, abandoned, cuts, unlearned, camera[SCENE_CAMERA_REASONS];
    uint64_t draws[SCENE_DRAW_REASONS], vp_mismatch;   // camera-projected draws whose matrix is not the scene's
} SceneCounts;

void vk_scene_start(void);                 // reads the options (vk_backend_make)
void vk_scene_stop(void);                  // logs the run's counts and frees the GPU objects
void vk_scene_bind(void);                  // a draw's or dispatch's bindings begin
void vk_scene_vertex_bank(unsigned bank, const VkSpan *span);
void vk_scene_sample(const VkTexView *v);  // one of its sampled images
void vk_scene_clear(VkImage image, float depth);   // an effective depth clear of image
int vk_scene_debug(void);
int vk_scene_resolved(void);           // the view drawn last was evaluated: its composite needs no anti-aliasing
int vk_scene_present_resolved(void);   // every view of the last frame was
int vk_scene_ao_metrics(const SceneFrame *view, VkImage depth, uint32_t w, uint32_t h, float metrics[4]);
// After bindings, before the pass: +1 to evaluate before this reader, -1 if a scaled fallback ran.
// Both require rebinding. Inside the view this can also jitter the viewport.
int vk_scene_draw(VkRec *r, const VkPipe *p, const VkGfxKey *k);
int vk_scene_dispatch(VkRec *r);           // the same for a dispatch: +1 ends the view before it, -1 a fallback ran
void vk_scene_evaluate(VkRec *r);          // closes the pass and runs the view's GPU work and its consumer
int vk_scene_history_held(void);           // the game is out of focus, or just back: a missing view keeps its history
void vk_scene_present(void);               // the frame's end, at each present
void vk_scene_retired(VkImage image);      // invalidate only a view using retired storage
const SceneFrame *vk_scene_frame(void);    // the view being drawn, or the last one
SceneCounts vk_scene_counts(void);
// Self-tests: decide a consumer, and replace the GPU part of an evaluation (NULL: the real one).
void vk_scene_test_consumer(int present);
typedef struct SceneEval SceneEval;
void vk_scene_test_gpu(int (*fn)(VkRec *r, const SceneEval *e));

// vk_scene_gpu.c: the GPU work of one evaluation, on the open recording. 1 when a consumer took the view.
struct SceneEval {
    const SceneFrame *frame;
    const TemporalCamera *previous;   // NULL after a cut
    uint64_t camera_token;            // the view's family and index (vk_scene_view_index), never an image address
    ViewCut cut;
    uint64_t submission;
};
unsigned vk_scene_view_index(uint64_t camera_token);
int vk_scene_gpu_evaluate(VkRec *r, const SceneEval *e);
void vk_scene_gpu_fallback(VkRec *r, const SceneFrame *f);
void vk_scene_gpu_release(unsigned index);   // a view that is no longer drawn
void vk_scene_gpu_stop(void);
