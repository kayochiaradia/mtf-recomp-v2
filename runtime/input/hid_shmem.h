// hid's shared memory: the console's format and the writes that fill it (npad.c decides what). doc:
// docs/dev/reference/input.md#the-shared-memory
#pragma once
#include <stdint.h>

#include "kernel/kernel.h"
#include "pad.h"

#define HID_SHMEM_SIZE 0x40000u
#define HID_NPADS 10   // No1..No8, Handheld, Other: the npad indices of hid_npad_index

KObject *hid_shmem(void);   // the shared memory object, formatted at first use (IAppletResource 0 hands it out)

// An npad's fixed fields (switchbrew "HID services", NpadInternalState): its style set, the full-key and Joy-Con
// colours ({attribute 0 Ok, 2 NoController; main, sub}), device type, system properties and battery levels (JoyDual or
// FullKey, left Joy-Con, right Joy-Con: 0..4). style 0: no controller.
typedef struct {
    uint32_t style, device_type;
    uint32_t full_color[3];   // attribute, main, sub
    uint32_t joy_color[5];    // attribute, left main, left sub, right main, right sub
    uint64_t system_properties;
    uint32_t battery[3];
} NpadIdentity;
void hid_shmem_npad_identity(int npad, const NpadIdentity *id);

// NpadAttribute bits of a sample (switchbrew: IsConnected, IsWired, IsLeftConnected, IsLeftWired, IsRightConnected,
// IsRightWired).
enum {
    NPAD_ATTR_CONNECTED = 1u << 0, NPAD_ATTR_WIRED = 1u << 1, NPAD_ATTR_LEFT_CONNECTED = 1u << 2,
    NPAD_ATTR_LEFT_WIRED = 1u << 3, NPAD_ATTR_RIGHT_CONNECTED = 1u << 4, NPAD_ATTR_RIGHT_WIRED = 1u << 5,
};
// One sample of an npad: each of its seven style lifos gets an entry numbered `sampling`; the lifo of `style` (the one
// the controller shows) carries ps with `attributes`, the others an idle entry. ps NULL: all idle.
// A sampling round's writes as one run (kernel.h, kern_shmem_batch): begin 1 before them, 0 after. --hid-batch 0
// leaves each write on its own, as before.
void hid_shmem_batch(int begin);
void hid_shmem_npad_sample(int npad, uint32_t style, uint64_t sampling, const PadState *ps, uint32_t attributes);

// nn::hid::SixAxisSensorState, as the SDK copies it out of the lifo (0x60 bytes; input.md#six-axis-sensors);
// attributes bit 0 IsConnected (the controller has the sensor), bit 1 IsInterpolated.
typedef struct {
    int64_t delta_ns, sampling;
    float accel[3], gyro[3], angle[3], direction[9];
    uint32_t attributes, reserved;
} SixAxisState;
// The six-axis lifo of an npad's sensor: style index 3..7 (FullKey, Handheld, JoyDual, JoyLeft, JoyRight) and the
// device (JoyDual: 0 left, 1 right). -1 when the pair names none.
int hid_shmem_six_axis_lifo(uint32_t style_index, uint32_t device);
void hid_shmem_six_axis_sample(int npad, int lifo, const SixAxisState *s);

// The npad condition (0x3e200; switchbrew names it, no fields): the Joy-Con hold type at +8, valid once the byte at
// +0xc is set (input.md#the-shared-memory). hid publishes it when the npads are activated and when it changes.
void hid_shmem_npad_hold_type(uint32_t hold);

// Reads back (the self-tests): bytes of the shared memory as the SDK would see them.
void hid_shmem_read(uint32_t off, void *out, uint32_t n);
void hid_shmem_test_reset(void);   // empty the sample histories, keeping the shared object
