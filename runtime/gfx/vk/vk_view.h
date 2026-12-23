// One consumer of a 3D view. All images are borrowed for evaluation, in GENERAL layout.
// doc: docs/dev/reference/vk-backend.md#the-per-view-contract
#pragma once
#include "vk_int.h"

typedef enum { VIEW_DOMAIN_UNKNOWN, VIEW_LINEAR, VIEW_AFTER_TONE_MAP } ViewDomain;
typedef enum { VIEW_SCENE, VIEW_INSET } ViewFamily;
typedef enum { VIEW_CUT_UNKNOWN, VIEW_CONTINUOUS, VIEW_FIRST_AFTER_CUT } ViewCut;

typedef struct {
    VkImage image;
    VkFormat format;
    uint32_t mip, layer;
    VkExtent2D extent;   // allocation at this mip, in texels
    VkRect2D rect;       // active pixels in this image's own coordinates
    VkImageAspectFlags aspect;
    VkImageView view;    // caller's interpretation (format and swizzle), optional for transfer-only outputs
    int whole_image;   // identity format/swizzle, single mip/layer/sample 2D allocation, producer verified
} ViewSurface;

typedef enum { VIEW_DEPTH_UNCONFIRMED, VIEW_NEAR_AT_ZERO, VIEW_NEAR_AT_ONE } ViewDepthDirection;

typedef struct {
    ViewSurface color, depth, output;
    // Stage 4 supplies these for a single scene writer. Zero means unconfirmed.
    ViewSurface motion, exposure;
    ViewSurface reactive, transparency;   // optional render-resolution masks, absent when image is zero
    enum { VIEW_PLANES_UNKNOWN, VIEW_FINITE_FAR, VIEW_INFINITE_FAR } planes;
    float near_plane, far_plane, vertical_fov, meters_per_unit, delta_ms;
    int perceptual_srgb;   // confirmed sRGB transfer for post-tone-map input
    // Render-resolution motion includes moving objects and excludes projection jitter.
    enum { VIEW_MOTION_UNKNOWN, VIEW_CURRENT_TO_PREVIOUS } motion_convention;
    float motion_scale[2];   // multiply encoded components to obtain render pixels, +x right, +y down
    int jitter_known;
    float jitter[2];         // projection offset actually used, in render pixels
    enum { VIEW_EXPOSURE_UNKNOWN, VIEW_EXPOSURE_IMAGE, VIEW_AUTO_EXPOSURE } exposure_mode;
    float pre_exposure;      // multiplier already applied to linear scene colour
    int storage_output;      // producer verified storage usage and created a writable image view
    ViewDomain domain;
    ViewFamily family;
    uint64_t camera;     // supplied stable identity, zero when replay cannot establish it
    ViewCut cut;
    uint64_t submission;   // timeline value of the job recording the evaluation
    ViewDepthDirection depth_direction;
    VkCompareOp depth_compare;
    float min_depth, max_depth;
    int clip_minus_one;
} ViewInput;

enum {
    VIEW_NEEDS_MOTION = 1, VIEW_NEEDS_JITTER = 2, VIEW_NEEDS_DEPTH_DIRECTION = 4,
    VIEW_NEEDS_EXPOSURE = 8, VIEW_NEEDS_CAMERA = 16, VIEW_NEEDS_CUT = 32,
    VIEW_NEEDS_DOMAIN = 64, VIEW_NEEDS_STORAGE = 128, VIEW_NEEDS_COLOR = 256, VIEW_NEEDS_DEPTH = 512,
    VIEW_NEEDS_MOTION_SCALE = 1024, VIEW_NEEDS_MOTION_CONVENTION = 2048, VIEW_NEEDS_PRE_EXPOSURE = 4096,
    VIEW_NEEDS_PROJECTION = 8192, VIEW_NEEDS_FRAME_TIME = 16384, VIEW_NEEDS_WHOLE_IMAGES = 32768,
    VIEW_TEMPORAL_INPUTS = VIEW_NEEDS_COLOR | VIEW_NEEDS_DEPTH | VIEW_NEEDS_STORAGE | VIEW_NEEDS_MOTION |
                           VIEW_NEEDS_JITTER | VIEW_NEEDS_DEPTH_DIRECTION | VIEW_NEEDS_EXPOSURE
};
typedef struct {
    unsigned domains;    // bit (1 << ViewDomain)
    int needs_history;
    int (*accepts)(const ViewInput *view);
    int (*init)(const ViewInput *view, void **state);
    int (*evaluate)(void *state, VkCommandBuffer cb, const ViewInput *view);
    void (*reset)(void *state);
    void (*destroy)(void *state, uint64_t last_submission);   // retire GPU objects after this fence
    unsigned requirements;
    int (*render_size)(VkExtent2D output, VkExtent2D *render);
    int (*pending)(void *state);  // retain the camera and render the original while initialisation runs
    VkFormat (*output_format)(void);   // optional override for the linear output
    // Optional first-use context with no images, camera identity or history. Linear, automatic exposure,
    // near at zero and infinite far only. The provider still validates the actual view before adoption.
    void *(*prepare)(VkExtent2D render, VkExtent2D output);
    int (*prepared)(void *state);
} ViewProvider;

typedef struct {
    const ViewProvider *provider;
    void *state;
    uint64_t camera, last_submission;
    ViewDepthDirection depth_direction;
    int clip_minus_one;
    ViewDomain domain;
    ViewFamily family;
    VkExtent2D sizes[6];  // allocation and active extent of colour, depth and output
    VkFormat formats[3];
    int exposure_mode, planes;
    int seen, evaluated;
} ViewHistory;

typedef struct {
    const ViewProvider *provider;
    void *state;
    VkExtent2D render, output;
} ViewPreparation;

enum { VK_VIEW_LIMIT = 8, VK_VIEW_KEEP_FRAMES = 60 };
typedef struct {
    ViewHistory views[VK_VIEW_LIMIT];
    ViewPreparation first;
    ViewHistory idle;   // one window-sized context, reusable only after completion and reset
    VkExtent2D window;
    unsigned remaining;
    int held;           // a view missing from the frame keeps its history (vk_scene_history_held)
    uint64_t completed, reused;
    uint64_t pending;   // views left original while an SDK prepares its history
} ViewSession;

// Embed first in each provider's camera object. The replay thread owns the list.
typedef struct ViewRetired {
    struct ViewRetired *next;
    uint64_t fence;
} ViewRetired;
void vk_view_retire(ViewRetired **list, ViewRetired *camera, uint64_t fence);
void vk_view_collect(ViewRetired **list, uint64_t completed, void (*dispose)(ViewRetired *));
extern const ViewProvider vk_view_copy;
unsigned vk_view_missing(const ViewProvider *provider, const ViewInput *view);
int vk_view_supported(const ViewProvider *p, const ViewInput *v);
int vk_view_evaluate(ViewSession *session, const ViewProvider *provider, VkCommandBuffer cb, const ViewInput *view);
int vk_view_prepare(ViewSession *session, const ViewProvider *provider, VkExtent2D output);
void vk_view_end_frame(ViewSession *session);
void vk_view_close(ViewSession *session);
int vk_view_whole(const ViewSurface *s, VkExtent2D size, VkImageAspectFlags aspect);
void vk_view_layouts(VkCommandBuffer cb, const ViewInput *v, int entering);
ViewSurface vk_view_surface(const VkTexView *texture, VkRect2D rect);
