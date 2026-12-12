// Compare consecutive unjittered poses in one view's world units.
#include "camera.h"

#include <math.h>

// doc: docs/dev/reference/vk-backend.md#camera-mathematics
int camera_cut(const TemporalCamera *previous, const TemporalCamera *current, int surface_changed) {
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
    const double radians = 0.017453292519943295;
    double scale = fmin(previous->near_plane, current->near_plane);
    if (distance2 > 100 * scale * scale || (trace - 1) / 2 < cos(1 * radians) ||
        fabs(current->vertical_fov - previous->vertical_fov) > 0.25 * radians)
        return 1;

    if (fabs(current->near_plane - previous->near_plane) > 0.04 * scale ||
        (isfinite(current->far_plane) &&
         fabs(current->far_plane - previous->far_plane) > 0.04 * fmin(current->far_plane, previous->far_plane)))
        return 1;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double a = previous->projection[i][j], b = current->projection[i][j];
            if (fabs(a - b) > 0.04 * fmax(1, fabs(a))) return 1;
        }
    return 0;
}
