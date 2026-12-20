// Compare consecutive unjittered poses in one view's world units.
#include "camera.h"

#include <math.h>

static const double radians = 0.017453292519943295;

// Check the direction as well as the speed. For two equal-rate turns the successive
// changes to the three basis vectors are almost equal over a few degrees.
// doc: docs/dev/reference/vk-backend.md#camera-mathematics
static int tracking(const TemporalCamera *a, const TemporalCamera *b, const TemporalCamera *c,
                    int turning, int zooming, double scale, double k) {
    if (!a) return 0;
    double v0 = 0, v1 = 0, dv = 0, w0 = 0, w1 = 0, dw = 0;
    for (int i = 0; i < 3; i++) {
        double u = b->eye[i] - a->eye[i], v = c->eye[i] - b->eye[i];
        v0 += u * u, v1 += v * v, dv += (u - v) * (u - v);
        for (int j = 0; j < 3; j++) {
            double p = b->axes[i][j] - a->axes[i][j], q = c->axes[i][j] - b->axes[i][j];
            w0 += p * p, w1 += q * q, dw += (p - q) * (p - q);
        }
    }
    if (dv > 0.25 * fmax(k * k * scale * scale, fmin(v0, v1))) return 0;
    if (turning && (w0 > 4 * (1 - cos(5 * k * radians)) || dw > 0.25 * fmin(w0, w1))) return 0;
    if (zooming) {
        double p = b->vertical_fov - a->vertical_fov, q = c->vertical_fov - b->vertical_fov;
        if (fabs(p) > 1.5 * k * radians || fabs(p - q) > 0.5 * fmin(fabs(p), fabs(q))) return 0;
    }
    return 1;
}

// doc: docs/dev/reference/vk-backend.md#camera-mathematics
int camera_cut(const TemporalCamera *older, const TemporalCamera *previous, const TemporalCamera *current,
               int surface_changed) {
    return camera_cut_steps(older, previous, current, surface_changed, 1);
}

// doc: docs/dev/reference/frame-pipeline.md#temporal-data-across-steps-without-a-picture
int camera_cut_steps(const TemporalCamera *older, const TemporalCamera *previous, const TemporalCamera *current,
                     int surface_changed, int steps) {
    double k = steps < 1 ? 1 : steps > 4 ? 4 : steps;   // the limits are per step of the game
    if (!previous || !current || surface_changed) return 1;
    if (previous->near_at_zero != current->near_at_zero ||
        previous->depth.clip_minus_one != current->depth.clip_minus_one ||
        previous->depth.min_depth != current->depth.min_depth ||
        previous->depth.max_depth != current->depth.max_depth ||
        isinf(previous->far_plane) != isinf(current->far_plane))
        return 1;

    double distance2 = 0, trace = 0;
    for (int i = 0; i < 3; i++) {
        double delta = current->eye[i] - previous->eye[i];
        distance2 += delta * delta;
        for (int j = 0; j < 3; j++) trace += previous->axes[i][j] * current->axes[i][j];
    }
    double scale = fmin(previous->near_plane, current->near_plane);
    double cosine = (trace - 1) / 2, zoom = fabs(current->vertical_fov - previous->vertical_fov);
    if (distance2 > 100 * k * k * scale * scale || cosine < cos(5 * k * radians) || zoom > 1.5 * k * radians) return 1;
    int turning = cosine < cos(k * radians), zooming = zoom > 0.25 * k * radians;
    if ((turning || zooming) && !tracking(older, previous, current, turning, zooming, scale, k)) return 1;

    if (fabs(current->near_plane - previous->near_plane) > 0.04 * k * scale ||
        (isfinite(current->far_plane) &&
         fabs(current->far_plane - previous->far_plane) > 0.04 * k * fmin(current->far_plane, previous->far_plane)))
        return 1;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double a = previous->projection[i][j], b = current->projection[i][j];
            if (fabs(a - b) > 0.04 * k * fmax(1, fabs(a))) return 1;
        }
    return 0;
}
