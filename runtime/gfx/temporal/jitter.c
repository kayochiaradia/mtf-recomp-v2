// Render-pixel projection offsets for an evaluated view. The caller owns the phase.
#include "camera.h"

#include <math.h>

// doc: docs/dev/reference/vk-backend.md#camera-mathematics
uint32_t camera_phase_count(uint32_t output_width, uint32_t scene_width, uint32_t provider_count) {
    if (!output_width || !scene_width) return 0;
    if (provider_count) return provider_count;
    double ratio = (double)output_width / scene_width;
    double count = fmax(16, ceil(8 * ratio * ratio));
    return count <= UINT32_MAX ? (uint32_t)count : 0;
}

static double halton(uint32_t n, uint32_t base) {
    double result = 0, weight = 1;
    while (n) {
        weight /= base;
        result += weight * (n % base);
        n /= base;
    }
    return result;
}

// doc: docs/dev/reference/vk-backend.md#camera-mathematics
int camera_jitter(uint32_t phase, uint32_t count, int width, int signed_height, CameraJitter *out) {
    if (!out || !count || width <= 0 || !signed_height) return 0;
    uint32_t index = phase % count + 1;
    out->pixels[0] = (float)(halton(index, 2) - 0.5);
    out->pixels[1] = (float)(halton(index, 3) - 0.5);
    for (int i = 0; i < 2; i++) {
        out->viewport[i] = out->pixels[i];
        out->clip[i] = 2 * out->pixels[i] / (i ? signed_height : width);
    }
    return 1;
}
