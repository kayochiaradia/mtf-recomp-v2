// Stateless camera inputs for a single evaluated view. All matrices multiply column vectors.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef enum { CAMERA_LESS = 1, CAMERA_LEQUAL = 3, CAMERA_GREATER = 4, CAMERA_GEQUAL = 6 } CameraCompare;
typedef struct {
    CameraCompare compare;
    float clear, min_depth, max_depth;
    int clip_minus_one;
} CameraDepth;

typedef struct {
    double vp[4][4], inverse[4][4], projection[4][4], axes[3][3], eye[3];
    double near_plane, far_plane, vertical_fov; // positive distances (+infinity allowed), radians
    CameraDepth depth;
    int near_at_zero;
} TemporalCamera;

// Reads the record-time little-endian VS c5 snapshot of the scene's c5-dependent writer.
// On failure ignore out and invalidate this view's history.
int camera_decode(const void *block, size_t bytes, CameraDepth depth, TemporalCamera *out);

typedef struct {
    float geometry[4][4], sky[3][4]; // shader rows, sky rows generate clip X, Y, W
} CameraReprojection;
void camera_reprojection(const TemporalCamera *previous, const TemporalCamera *current, CameraReprojection *out);

// Pixel centres in the active view, e.g. (0.5, 0.5), corrected for the current viewport jitter.
// signed_height < 0 for an upward NDC Y axis. Returns zero on an undefined projection.
int camera_motion(const CameraReprojection *map, CameraDepth depth, int width, int signed_height, double pixel_x,
                  double pixel_y, double device_z, double vector[2]);

typedef struct {
    float pixels[2], viewport[2], clip[2];
} CameraJitter;
uint32_t camera_phase_count(uint32_t output_width, uint32_t scene_width, uint32_t provider_count);
int camera_jitter(uint32_t phase, uint32_t count, int width, int signed_height, CameraJitter *out);

// Pass NULL for absent/unevaluated cameras. surface_changed includes active and allocation sizes and formats.
int camera_cut(const TemporalCamera *previous, const TemporalCamera *current, int surface_changed);
