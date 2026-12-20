// Synthetic pinhole cameras. No game blocks, GPU or SDK is needed.
#include "selftest.h"
#include "temporal/camera.h"

#include <math.h>
#include <string.h>

static const CameraDepth forward = {CAMERA_LESS, 1, 0, 1, 1};
static const double origin[3] = {0};

// Build a right-handed camera from a known pose. Axis 1 is yaw, axis 2 is roll.
static void block(float data[256], const double eye[3], int axis, double angle, double focal, CameraDepth depth,
                  double near_z, double far_z) {
    double v[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    int a = (axis + 1) % 3, b = (axis + 2) % 3;
    v[a][a] = v[b][b] = cos(angle);
    v[a][b] = -sin(angle);
    v[b][a] = sin(angle);
    double low = depth.clip_minus_one ? -1 : 0;
    int reversed =
        (depth.compare == CAMERA_GREATER || depth.compare == CAMERA_GEQUAL) == (depth.min_depth < depth.max_depth);
    double zn = reversed ? 1 : low, zf = reversed ? low : 1;
    double offset = (zn - zf) * near_z / (1 - near_z / far_z);
    double p[4][4] = {{focal, 0, 0, 0}, {0, focal, 0, 0}, {0, 0, offset / near_z - zn, offset}, {0, 0, -1, 0}};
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

static TemporalCamera pose(const double eye[3], int axis, double angle, double focal) {
    TemporalCamera c = {0};
    float bytes[256];
    block(bytes, eye, axis, angle, focal, forward, 1, 64);
    CHECK(camera_decode(bytes, sizeof bytes, forward, &c));
    return c;
}

static void decode(Cpu *cpu) {
    (void)cpu;
    for (int reversed = 0; reversed < 2; reversed++)
        for (int clip = 0; clip < 2; clip++)
            for (int infinite = 0; infinite < 2; infinite++) {
                CameraDepth d = {reversed ? CAMERA_GEQUAL : CAMERA_LEQUAL, reversed ? 0 : 1, 0, 1, clip};
                double far_z = infinite ? INFINITY : 64;
                float bytes[256];
                TemporalCamera c;
                block(bytes, origin, 1, 0, 2, d, 0.5, far_z);
                CHECK(camera_decode(bytes, sizeof bytes, d, &c));
                CHECK_EQ(c.near_at_zero, !reversed);
                CHECK(fabs(c.near_plane - 0.5) < 1e-6);
                CHECK(infinite ? isinf(c.far_plane) : fabs(c.far_plane - 64) < 0.001);
                CHECK(fabs(c.vertical_fov - 2 * atan(0.5)) < 1e-8);
                d.clear = 1 - d.clear;
                CHECK(!camera_decode(bytes, sizeof bytes, d, &c));
            }
    float bytes[256];
    TemporalCamera c;
    block(bytes, origin, 1, 0, 1e-12, forward, 1, 64);
    CHECK(!camera_decode(bytes, sizeof bytes, forward, &c));
    block(bytes, origin, 1, 0, 1, forward, 1, 64);
    CHECK(!camera_decode(bytes, 0x16f, forward, &c));
    bytes[0] = NAN;
    CHECK(!camera_decode(bytes, sizeof bytes, forward, &c));
    bytes[0] = 1;
    bytes[14] = 0;
    CHECK(!camera_decode(bytes, sizeof bytes, forward, &c));
    memset(bytes, 0, sizeof bytes);
    CHECK(!camera_decode(bytes, sizeof bytes, forward, &c));
}

static void expected(const CameraReprojection *map, int width, int h, double x, double y, double z, double dx,
                     double dy) {
    double vector[2];
    CHECK(camera_motion(map, forward, width, -h, (x + 1) * width / 2, (1 - y) * h / 2, z, vector));
    CHECK(fabs(vector[0] - dx) < 0.01 && fabs(vector[1] - dy) < 0.01);
}

static void vectors(Cpu *cpu) {
    (void)cpu;
    double angle = 0.13, cs = cos(angle), sn = sin(angle);
    const double eye[] = {0.4, -0.2, 1};
    TemporalCamera base = pose(origin, 1, 0, 1), pan = pose(origin, 1, angle, 1);
    TemporalCamera roll = pose(origin, 2, angle, 1), zoom = pose(origin, 1, 0, 2);
    TemporalCamera dolly = pose(eye, 1, 0, 1);
    CameraReprojection still, yaw_map, roll_map, zoom_map, dolly_map;
    camera_reprojection(&pan, &pan, &still);
    camera_reprojection(&base, &pan, &yaw_map);
    camera_reprojection(&base, &roll, &roll_map);
    camera_reprojection(&base, &zoom, &zoom_map);
    camera_reprojection(&base, &dolly, &dolly_map);
    for (int scale = 1; scale <= 3; scale += 2) {
        int w = 1280 * scale, h = 720 * scale;
        for (int py = 0; py < h; py += 37)
            for (int px = 0; px < w; px += 47) {
                double x = 2 * (px + 0.5) / w - 1, y = 1 - 2 * (py + 0.5) / h;
                // Device depth of a point t=8 along the current ray, near=1, far=64.
                double z = 64.0 / 63 * (1 - 1.0 / 8);
                double yaw_x = (cs * x + sn) / (cs - sn * x), yaw_y = y / (cs - sn * x);
                expected(&yaw_map, w, h, x, y, z, (yaw_x - x) * w / 2, (y - yaw_y) * h / 2);
                expected(&yaw_map, w, h, x, y, 1, (yaw_x - x) * w / 2, (y - yaw_y) * h / 2);
                expected(&roll_map, w, h, x, y, z, (cs * x + sn * y - x) * w / 2, (y + sn * x - cs * y) * h / 2);
                expected(&zoom_map, w, h, x, y, z, -x * w / 4, y * h / 4);
                expected(&dolly_map, w, h, x, y, z, ((8 * x + eye[0]) / 7 - x) * w / 2,
                         (y - (8 * y + eye[1]) / 7) * h / 2);
                double mv[2];
                CHECK(camera_motion(&dolly_map, forward, w, -h, px + 0.5, py + 0.5, 1, mv) && mv[0] == 0 && mv[1] == 0);
                for (int i = 0; i <= 4; i++)
                    CHECK(camera_motion(&still, forward, w, -h, px + 0.5, py + 0.5, i * 0.25, mv) && mv[0] == 0 &&
                          mv[1] == 0);
            }
    }
}

// Equivalent finite points after the viewport depth transform, including a downward NDC Y axis.
static void depth_vectors(Cpu *cpu) {
    (void)cpu;
    const double shifted[] = {0, 1, 0};
    for (int reversed = 0; reversed < 2; reversed++)
        for (int clip = 0; clip < 2; clip++)
            for (int flip = 0; flip < 2; flip++) {
                CameraDepth d = {reversed ? CAMERA_GREATER : CAMERA_LESS, reversed ? 0 : 1, flip ? 0.9f : 0.2f,
                                 flip ? 0.2f : 0.9f, clip};
                TemporalCamera prev, cur;
                float bytes[256];
                block(bytes, origin, 1, 0, 1, d, 1, 64);
                CHECK(camera_decode(bytes, sizeof bytes, d, &prev));
                block(bytes, shifted, 1, 0, 1, d, 1, 64);
                CHECK(camera_decode(bytes, sizeof bytes, d, &cur));
                CameraReprojection m;
                camera_reprojection(&prev, &cur, &m);
                double z = 64.0 / 63 * (1 - 1.0 / 8);
                if (reversed != flip) z = 1 - z;
                double device_z = d.min_depth + z * (d.max_depth - d.min_depth);
                double mv[2];
                CHECK(camera_motion(&m, d, 1280, 720, 640.5, 360.5, device_z, mv));
                CHECK(fabs(mv[0]) < 0.01 && fabs(mv[1] - 45) < 0.01);
                CHECK(camera_motion(&m, d, 1280, 720, 640.5, 360.5, d.clear, mv) && mv[0] == 0 && mv[1] == 0);
            }
}

// First-principles check, independent of the module's inverse and ray algebra: project one world point through each
// camera's own VP bytes, convert the clip result to a pixel and a device depth the way the viewport transform does,
// and require camera_motion() to return (previous pixel - current pixel). The real projection shape is used: near 0.1,
// infinite far, both clip ranges, a viewport with a negative height (NDC +Y at the top row).
static void project(const float bytes[256], CameraDepth d, int w, int h, const double world[3], double px[2],
                    double *device_z) {
    double clip[4] = {0};
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++) clip[i] += bytes[i * 4 + k] * (k < 3 ? world[k] : 1);
    double x = clip[0] / clip[3], y = clip[1] / clip[3], z = clip[2] / clip[3];
    px[0] = (x + 1) * w / 2;
    px[1] = (1 - y) * h / 2;
    *device_z = d.min_depth + (d.clip_minus_one ? (z + 1) / 2 : z) * (d.max_depth - d.min_depth);
}

static void world_points(Cpu *cpu) {
    (void)cpu;
    const int w = 1280, h = 720;
    for (int clip = 0; clip < 2; clip++) {
        CameraDepth d = {CAMERA_LESS, 1, 0, 1, clip};
        // Hand case: the point straight ahead of the previous camera sits at the centre column. The current camera
        // has turned so that point lies exactly 100 pixels off centre (tan(angle) * 640 = 100 for focal 1).
        double angle = atan(100.0 / 640), ahead[3] = {0, 0, -10};
        float prev_bytes[256], cur_bytes[256];
        block(prev_bytes, origin, 1, 0, 1, d, 0.1, INFINITY);
        block(cur_bytes, origin, 1, angle, 1, d, 0.1, INFINITY);
        TemporalCamera prev, cur;
        CHECK(camera_decode(prev_bytes, sizeof prev_bytes, d, &prev) && camera_decode(cur_bytes, sizeof cur_bytes, d, &cur));
        CameraReprojection map;
        camera_reprojection(&prev, &cur, &map);
        double pp[2], cp[2], pz, cz, mv[2];
        project(prev_bytes, d, w, h, ahead, pp, &pz);
        project(cur_bytes, d, w, h, ahead, cp, &cz);
        CHECK(fabs(pp[0] - 640) < 1e-3 && fabs(fabs(cp[0] - 640) - 100) < 1e-3); // the 100 pixel pan, by hand
        CHECK(camera_motion(&map, d, w, -h, cp[0], cp[1], cz, mv));
        CHECK(fabs(mv[0] - (pp[0] - cp[0])) < 0.02 && fabs(mv[1] - (pp[1] - cp[1])) < 0.02);
        CHECK(fabs(fabs(mv[0]) - 100) < 0.02 && mv[0] * (cp[0] - 640) < 0); // previous minus current, +X right
        // Scattered points, depth from 0.5 to 90 units, three poses including a translation.
        const double eyes[3][3] = {{0, 0, 0}, {0.3, -0.1, 0.5}, {-1.2, 0.4, 2}};
        for (int e = 0; e < 3; e++) {
            block(cur_bytes, eyes[e], 1, 0.02 * e, 1.3, d, 0.1, INFINITY);
            block(prev_bytes, origin, 1, 0, 1.3, d, 0.1, INFINITY);
            CHECK(camera_decode(prev_bytes, sizeof prev_bytes, d, &prev) &&
                  camera_decode(cur_bytes, sizeof cur_bytes, d, &cur));
            camera_reprojection(&prev, &cur, &map);
            for (int i = 0; i < 40; i++) {
                double t = 0.5 + i * 2.25, p[3] = {sin(i * 1.7) * t * 0.4, cos(i * 2.3) * t * 0.3, -t};
                project(prev_bytes, d, w, h, p, pp, &pz);
                project(cur_bytes, d, w, h, p, cp, &cz);
                if (cp[0] < 0 || cp[0] > w || cp[1] < 0 || cp[1] > h || pz <= 0 || cz <= 0) continue;
                CHECK(camera_motion(&map, d, w, -h, cp[0], cp[1], cz, mv));
                CHECK(fabs(mv[0] - (pp[0] - cp[0])) < 0.05 && fabs(mv[1] - (pp[1] - cp[1])) < 0.05);
            }
        }
    }
}

static void jitter(Cpu *cpu) {
    (void)cpu;
    const unsigned widths[] = {1280, 1920, 2560, 3840}, counts[] = {16, 18, 32, 72};
    CameraJitter j;
    for (int i = 0; i < 4; i++) {
        unsigned count = camera_phase_count(widths[i], 1280, 0);
        CHECK_EQ(count, counts[i]);
        double sum[2] = {0};
        for (unsigned phase = 0; phase < count; phase++) {
            CHECK(camera_jitter(phase, count, 1280, -720, &j));
            for (int k = 0; k < 2; k++) sum[k] += j.pixels[k];
            CHECK(j.viewport[0] == j.pixels[0] && j.viewport[1] == j.pixels[1]);
            CHECK(fabs(j.clip[0] * 640 - j.pixels[0]) < 1e-6 && fabs(j.clip[1] * (-360) - j.pixels[1]) < 1e-6);
        }
        CHECK(fabs(sum[0] / count) < 0.06 && fabs(sum[1] / count) < 0.06);
        CHECK(camera_jitter(count, count, 1280, 720, &j) && j.pixels[0] == 0 && fabs(j.pixels[1] + 1.0 / 6) < 1e-7);
        CHECK(camera_jitter(1, count, 1280, 720, &j) && j.pixels[0] == -0.25 && fabs(j.pixels[1] - 1.0 / 6) < 1e-7);
    }
    CHECK_EQ(camera_phase_count(1280, 1280, 8), 8);
    CHECK_EQ(camera_phase_count(1, 0, 0), 0);
    CHECK(!camera_jitter(0, 0, 1280, 720, &j));
}

static void cuts(Cpu *cpu) {
    (void)cpu;
    TemporalCamera base = pose(origin, 1, 0, 1), last = base;
    CHECK(camera_cut(NULL, NULL, &base, 0) && camera_cut(NULL, &base, NULL, 0) && camera_cut(NULL, &base, &base, 1));
    for (int step = 1; step <= 2; step++) {
        last = base;
        for (int frame = step; frame < 120; frame += step) {
            double eye[] = {0.02 * frame, 0, 0};
            TemporalCamera next = pose(eye, 1, frame * 0.001, 1);
            CHECK(!camera_cut(NULL, &last, &next, 0));
            last = next;
        }
    }
    TemporalCamera roll = pose(origin, 2, 0.04, 1), zoom = pose(origin, 1, 0, 1.1);
    const double eye[] = {11, 0, 0};
    TemporalCamera jump = pose(eye, 1, 0, 1);
    CHECK(camera_cut(NULL, &base, &roll, 0) && camera_cut(NULL, &base, &zoom, 0) && camera_cut(NULL, &base, &jump, 0));
    CHECK(!camera_cut(NULL, &jump, &jump, 0));

    // A pan accelerates through the single-step limit, then keeps turning. A direction
    // reversal, new axis, lens jump, or a large change of position still starts a new shot.
    TemporalCamera a = pose(origin, 1, .014, 1), b = pose(origin, 1, .034, 1);
    TemporalCamera c = pose(origin, 1, .060, 1), sideways = pose(origin, 0, .060, 1);
    CHECK(camera_cut(NULL, &a, &b, 0));
    CHECK(!camera_cut(&base, &a, &b, 0));
    CHECK(!camera_cut(&a, &b, &c, 0));
    CHECK(camera_cut(&a, &b, &a, 0));
    CHECK(camera_cut(&a, &b, &sideways, 0));
    CHECK(camera_cut(&a, &b, &c, 1));
    CHECK(camera_cut(&base, &base, &b, 0));
    TemporalCamera pan = pose(origin, 1, .13, 1), too_fast = pose(origin, 1, .26, 1);
    CHECK(camera_cut(&base, &pan, &too_fast, 0));
    const double other_eye[] = {5.0, 0, 0};
    TemporalCamera elsewhere = pose(other_eye, 1, .060, 1);
    CHECK(camera_cut(&a, &b, &elsewhere, 0));
    TemporalCamera zoom1 = pose(origin, 1, 0, 1.01), zoom2 = pose(origin, 1, 0, 1.02);
    CHECK(!camera_cut(&base, &zoom1, &zoom2, 0));
    CHECK(camera_cut(&base, &zoom1, &base, 0));
    CHECK(camera_cut(&base, &zoom1, &zoom, 0));
    CHECK(camera_cut(&base, &base, &zoom1, 0));
    TemporalCamera relens = pose(origin, 1, .060, 1.01);
    CHECK(camera_cut(&a, &b, &relens, 0));
}

// A picture every k steps of the game (frame-pipeline.md#temporal-data-across-steps-without-a-picture): a steady pan
// whose turn per picture passes the one-step limit is no cut at k = 2; a reversal or a far jump still is.
static void cut_steps(Cpu *cpu) {
    (void)cpu;
    TemporalCamera a = pose(origin, 1, 0, 1), b = pose(origin, 1, .12, 1), c = pose(origin, 1, .24, 1);
    CHECK(camera_cut_steps(&a, &b, &c, 0, 1));
    CHECK(!camera_cut_steps(&a, &b, &c, 0, 2));
    CHECK(camera_cut_steps(&a, &b, &a, 0, 2));
    CHECK(camera_cut_steps(&a, &b, &c, 1, 4));
    CHECK(camera_cut(&a, &b, &c, 0) == camera_cut_steps(&a, &b, &c, 0, 1));
    TemporalCamera base = pose(origin, 1, 0, 1);
    const double near_eye[] = {11, 0, 0}, far_eye[] = {25, 0, 0};
    TemporalCamera moved = pose(near_eye, 1, 0, 1), jump = pose(far_eye, 1, 0, 1);
    CHECK(camera_cut_steps(NULL, &base, &moved, 0, 1) && !camera_cut_steps(NULL, &base, &moved, 0, 2));
    CHECK(camera_cut_steps(NULL, &base, &jump, 0, 2));
    // out of range steps are read as the nearest of 1 and 4
    CHECK(camera_cut_steps(&a, &b, &c, 0, 0) && !camera_cut_steps(&a, &b, &c, 0, 9));
}

const SelfTest st_camera_math[] = {{"gfx-camera-decode", NULL, decode},
                                   {"gfx-camera-motion", NULL, vectors},
                                   {"gfx-camera-depth-motion", NULL, depth_vectors},
                                   {"gfx-camera-world-points", NULL, world_points},
                                   {"gfx-camera-jitter", NULL, jitter},
                                   {"gfx-camera-cuts", NULL, cuts},
                                   {"gfx-camera-cut-steps", NULL, cut_steps},
                                   {NULL, NULL, NULL}};
