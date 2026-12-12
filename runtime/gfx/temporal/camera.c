// Decode the court camera block and confirm its projection against the recorded depth state.
#include "camera.h"

#include <math.h>
#include <string.h>

static double word(const unsigned char *bytes, size_t offset) {
    float value;
    memcpy(&value, bytes + offset, sizeof value); // supported targets are little-endian, the snapshot may be unaligned
    return value;
}

static double row_norm(const double row[4]) { return fabs(row[0]) + fabs(row[1]) + fabs(row[2]) + fabs(row[3]); }

static int inverse4(const double m[4][4], double out[4][4]) {
    double a[4][8] = {0}, norm = 0, inv_norm = 0;
    for (int i = 0; i < 4; i++) {
        memcpy(a[i], m[i], 4 * sizeof(double));
        a[i][4 + i] = 1;
        norm = fmax(norm, row_norm(m[i]));
    }
    for (int col = 0; col < 4; col++) {
        int pivot = col;
        for (int i = col + 1; i < 4; i++)
            if (fabs(a[i][col]) > fabs(a[pivot][col])) pivot = i;
        double divisor = a[pivot][col];
        if (divisor == 0) return 0;
        for (int j = 0; j < 8; j++) {
            double value = a[pivot][j];
            a[pivot][j] = a[col][j];
            a[col][j] = value / divisor;
        }
        for (int i = 0; i < 4; i++) {
            if (i == col) continue;
            double factor = a[i][col];
            for (int j = 0; j < 8; j++) a[i][j] -= factor * a[col][j];
        }
    }
    for (int i = 0; i < 4; i++) {
        memcpy(out[i], a[i] + 4, 4 * sizeof(double));
        inv_norm = fmax(inv_norm, row_norm(out[i]));
    }
    return norm * inv_norm < 1e10;
}

static int depth_planes(TemporalCamera *c) {
    CameraDepth d = c->depth;
    if (!(d.min_depth >= 0 && d.min_depth <= 1 && d.max_depth >= 0 && d.max_depth <= 1) || d.min_depth == d.max_depth ||
        (d.clip_minus_one != 0 && d.clip_minus_one != 1))
        return 0;
    int less = d.compare == CAMERA_LESS || d.compare == CAMERA_LEQUAL;
    if (!less && d.compare != CAMERA_GREATER && d.compare != CAMERA_GEQUAL) return 0;
    if (!(d.clear >= 0 && d.clear <= 1)) return 0;
    if (less ? d.clear < fmax(d.min_depth, d.max_depth) : d.clear > fmin(d.min_depth, d.max_depth)) return 0;
    int near_low_clip = less == (d.min_depth < d.max_depth);
    double low = d.clip_minus_one ? -1 : 0;
    // For view-space distance t = -z, NDC depth is -P22 + P23/t.
    double near_den = (near_low_clip ? low : 1) + c->projection[2][2];
    double far_den = (near_low_clip ? 1 : low) + c->projection[2][2];
    if (near_den == 0) return 0;
    c->near_plane = c->projection[2][3] / near_den;
    c->far_plane = far_den == 0 ? INFINITY : c->projection[2][3] / far_den;
    c->near_at_zero = less;
    return c->near_plane > 0 && c->far_plane > c->near_plane;
}

// doc: docs/dev/reference/vk-backend.md#camera-mathematics
int camera_decode(const void *block, size_t bytes, CameraDepth depth, TemporalCamera *out) {
    if (!block || !out || bytes < 0x170) return 0;
    TemporalCamera c = {.depth = depth};
    double v[4][4] = {{0}};
    v[3][3] = 1;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            size_t offset = 16 * i + 4 * j;
            c.vp[i][j] = word(block, offset);
            c.projection[i][j] = word(block, 0x130 + offset);
            if (i < 3) v[i][j] = word(block, 0x90 + offset);
            if (!isfinite(c.vp[i][j]) || !isfinite(c.projection[i][j]) || !isfinite(v[i][j])) return 0;
        }

    const double (*p)[4] = c.projection;
    if (p[3][2] != -1 || p[3][0] || p[3][1] || p[3][3] || p[0][0] <= 0 || p[1][1] <= 0 || p[0][1] || p[1][0] ||
        p[0][3] || p[1][3] || p[2][0] || p[2][1])
        return 0;
    for (int i = 0; i < 3; i++) {
        memcpy(c.axes[i], v[i], sizeof c.axes[i]);
        for (int j = 0; j < 3; j++) {
            double dot = 0;
            for (int k = 0; k < 3; k++) dot += v[i][k] * v[j][k];
            if (fabs(dot - (i == j)) > 1e-4) return 0;
            c.eye[i] -= v[j][i] * v[j][3];
        }
    }
    // A reflected frame has orthogonal rows too but is not a camera rotation.
    double handed = 0;
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3, k = (i + 2) % 3;
        handed += v[0][i] * (v[1][j] * v[2][k] - v[1][k] * v[2][j]);
    }
    if (handed < 0.999) return 0;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double product = 0;
            for (int k = 0; k < 4; k++) product += p[i][k] * v[k][j];
            if (fabs(product - c.vp[i][j]) > 2e-5 * fmax(1, fabs(product))) return 0;
        }
    if (!inverse4(c.vp, c.inverse) || !depth_planes(&c)) return 0;
    c.vertical_fov = atan2(1 + p[1][2], p[1][1]) + atan2(1 - p[1][2], p[1][1]);
    *out = c;
    return 1;
}
