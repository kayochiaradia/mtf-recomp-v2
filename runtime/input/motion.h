// The six-axis sensor's fusion: what the console's hid derives from a controller's accelerometer and gyro for
// nn::hid::SixAxisSensorState (the angle and the direction). doc: docs/dev/reference/input.md#six-axis-sensors
#pragma once
#include "pad.h"

typedef struct {
    double R[3][3];    // controller -> reference frame; row i = reference axis i in controller coordinates
    double angle[3];   // integrated revolutions per axis
    int restart;       // the next sample starts a fresh orientation from its gravity
} Motion;

typedef struct {
    float accel[3], gyro[3];   // as PadMotion: G, revolutions a second
    float angle[3];            // revolutions turned about each axis since the sensor started
    float direction[9];        // the controller's x, y and z axes in a reference frame whose z is up (3 x 3, by axis)
} MotionOut;

void motion_reset(Motion *m);
// One sample `dt` seconds after the one before (the first after a reset aligns to its gravity and turns nothing).
void motion_step(Motion *m, const PadMotion *in, double dt, MotionOut *out);
