// The six-axis sensor's fusion. doc: docs/dev/reference/input.md#six-axis-sensors
//
// Ported from mkw-recomp runtime/input/motion_fusion.c @ 6de36c1 (MIT; itself adapted from MacNativeGames
// games/totk/runtime/motion_fusion.c @ b75be8cf, MIT), THIRD_PARTY_NOTICES.md. Reorganised for this runtime: the
// history ring and its lock went to the hid shared memory's lifo (npad.c writes each sample there); what is left is
// the orientation alone, owned by its caller.
//
// Input per sample, in the console's frame (pad.h PadMotion): acceleration in G as gravity reads (lying face up z =
// -1 G) and angular velocity in revolutions a second. Output as the console reports it: the same two, angle = the
// integrated revolutions per axis, direction = the controller's three axes in a reference frame whose z is up. The
// orientation is integrated from the gyro and, while the controller is not being accelerated (|a| within 15 % of
// 1 G), pulled toward the measured gravity (Mahony, gain 0.5/s: about 2 s), as the console's sensor fusion keeps
// tilt; yaw has no reference and drifts with the gyro's bias.
#include "motion.h"

#include <math.h>
#include <string.h>

static double norm3(const double v[3]) { return sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
static void cross3(const double a[3], const double b[3], double out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}
// Rows, from the up row (the one the gravity correction keeps right).
static void orthonormalize(double R[3][3]) {
    double n = norm3(R[2]);
    for (int j = 0; j < 3; j++) R[2][j] /= n;
    double d = R[0][0] * R[2][0] + R[0][1] * R[2][1] + R[0][2] * R[2][2];
    for (int j = 0; j < 3; j++) R[0][j] -= d * R[2][j];
    n = norm3(R[0]);
    for (int j = 0; j < 3; j++) R[0][j] /= n;
    cross3(R[2], R[0], R[1]);
}
// A fresh orientation: z up against the measured gravity, x as close to the controller's x as that allows.
static void align_to(double R[3][3], const double acc[3]) {
    double n = norm3(acc), up[3] = {0, 0, 1}, x[3] = {1, 0, 0};
    if (n > 0.5)
        for (int j = 0; j < 3; j++) up[j] = -acc[j] / n;
    if (fabs(up[0]) > 0.9) x[0] = 0, x[1] = 1;
    memcpy(R[2], up, sizeof up);
    memcpy(R[0], x, sizeof x);
    orthonormalize(R);
}
// Body-frame rate w in rad/s: R = R * exp([w] dt), the rate plus the gravity pull.
static void integrate(double R[3][3], const double gyro[3], const double acc[3], double dt) {
    double w[3] = {gyro[0], gyro[1], gyro[2]}, n = norm3(acc);
    if (fabs(n - 1) < 0.15) {   // not being accelerated: turn the estimated down toward the measured one
        const double kp = 0.5;
        double measured[3] = {acc[0] / n, acc[1] / n, acc[2] / n}, estimated[3] = {-R[2][0], -R[2][1], -R[2][2]}, e[3];
        cross3(measured, estimated, e);
        for (int j = 0; j < 3; j++) w[j] += kp * e[j];
    }
    double rate = norm3(w), theta = rate * dt;
    if (theta < 1e-12) return;
    double k[3] = {w[0] / rate, w[1] / rate, w[2] / rate}, s = sin(theta), c = 1 - cos(theta);
    double K[3][3] = {{0, -k[2], k[1]}, {k[2], 0, -k[0]}, {-k[1], k[0], 0}}, E[3][3], out[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            double kk = 0;
            for (int q = 0; q < 3; q++) kk += K[i][q] * K[q][j];
            E[i][j] = (i == j) + s * K[i][j] + c * kk;
        }
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            double v = 0;
            for (int q = 0; q < 3; q++) v += R[i][q] * E[q][j];
            out[i][j] = v;
        }
    memcpy(R, out, sizeof out);
    orthonormalize(R);
}

void motion_reset(Motion *m) {
    memset(m, 0, sizeof *m);
    m->restart = 1;
}

void motion_step(Motion *m, const PadMotion *in, double dt, MotionOut *out) {
    double acc[3], rad[3];
    for (int i = 0; i < 3; i++) acc[i] = in->accel[i], rad[i] = in->gyro[i] * 2 * M_PI;
    if (m->restart) {
        align_to(m->R, acc);
        memset(m->angle, 0, sizeof m->angle);
        m->restart = 0;
        dt = 0;
    } else integrate(m->R, rad, acc, dt);
    for (int i = 0; i < 3; i++) {
        m->angle[i] += in->gyro[i] * dt;
        out->accel[i] = in->accel[i];
        out->gyro[i] = in->gyro[i];
        out->angle[i] = (float)m->angle[i];
        for (int j = 0; j < 3; j++) out->direction[i * 3 + j] = (float)m->R[j][i];   // axis i in the reference frame
    }
}
