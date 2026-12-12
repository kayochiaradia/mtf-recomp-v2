// Unjittered current-to-previous clip transforms, narrowed only after composing in double.
#include "camera.h"

#include <math.h>

// doc: docs/dev/reference/vk-backend.md#camera-mathematics
void camera_reprojection(const TemporalCamera *previous, const TemporalCamera *current, CameraReprojection *out) {
    // I + (prev - cur) * inverse(cur) retains small motion and is exactly I for identical poses.
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double value = i == j;
            for (int k = 0; k < 4; k++)
                value += (previous->vp[i][k] - current->vp[i][k]) * current->inverse[k][j];
            out->geometry[i][j] = (float)value;
        }

    // Inverse-project (x,y,1) to a ray, then carry its direction into previous clip space.
    // Setting world w=0 explicitly removes eye translation even for a finite far plane.
    const double (*p)[4] = current->projection;
    double rays[3][4] = {{1 / p[0][0], 0, 0, p[0][2] / p[0][0]}, {0, 1 / p[1][1], 0, p[1][2] / p[1][1]}, {0, 0, 0, -1}};
    double world[3][4] = {{0}};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++)
            for (int k = 0; k < 3; k++) world[i][j] += current->axes[k][i] * rays[k][j];
    for (int i = 0; i < 3; i++) {
        int row = i == 2 ? 3 : i;
        for (int j = 0; j < 4; j++) {
            double value = row == j;
            for (int k = 0; k < 3; k++)
                value += (previous->vp[row][k] - current->vp[row][k]) * world[k][j];
            out->sky[i][j] = (float)value;
        }
    }
}

// doc: docs/dev/reference/vk-backend.md#camera-mathematics
int camera_motion(const CameraReprojection *map, CameraDepth depth, int width, int signed_height, double pixel_x,
                  double pixel_y, double device_z, double vector[2]) {
    vector[0] = vector[1] = 0;
    if (width <= 0 || !signed_height || !isfinite(pixel_x) || !isfinite(pixel_y) || !(device_z >= 0 && device_z <= 1) ||
        depth.min_depth == depth.max_depth)
        return 0;
    double z = (device_z - depth.min_depth) / (depth.max_depth - depth.min_depth);
    double pos[4] = {2 * pixel_x / width - 1, (2 * pixel_y - fabs((double)signed_height)) / signed_height,
                     depth.clip_minus_one ? 2 * z - 1 : z, 1};
    double prev[3] = {0};
    for (int i = 0; i < 3; i++) {
        const float *row = device_z == depth.clear ? map->sky[i] : map->geometry[i == 2 ? 3 : i];
        for (int j = 0; j < 4; j++) prev[i] += row[j] * pos[j];
    }
    if (!(prev[2] > 0)) return 0;
    double x = (prev[0] / prev[2] - pos[0]) * width / 2;
    double y = (prev[1] / prev[2] - pos[1]) * signed_height / 2;
    if (!isfinite(x) || !isfinite(y) || fabs(x) > 65504 || fabs(y) > 65504) return 0;
    vector[0] = x;
    vector[1] = y;
    return 1;
}
