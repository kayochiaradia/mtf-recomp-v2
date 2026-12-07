// hid's shared memory: the format the console's hid writes and the SDK's nn::hid reads, and the controllers in it.
// doc: docs/dev/reference/input.md#the-shared-memory
#pragma once
#include <stdint.h>

#include "kernel/kernel.h"
#include "pad.h"

#define HID_SHMEM_SIZE 0x40000u   // SharedMemoryHolder::Attach maps 0x40000 bytes (sdk+0x65a1f0)

// The shared memory, made and formatted at the first call.
KObject *hid_shmem(void);

// What the application set (IHidServer). Each re-checks which npads have a controller and signals the style-set
// update event of an npad whose style changed.
void hid_npad_set_styles(uint32_t styles);
void hid_npad_set_ids(const uint32_t *ids, int n);
void hid_npad_activate(void);
uint32_t hid_npad_styles(void);

// The controller for player 1 (npad No1). Before the npads are activated; the device lives for the run.
void hid_npad_attach(PadDevice *d);

uint32_t hid_npad_style(uint32_t npad_id);    // the style the npad shows (0: no controller)
void hid_npad_disconnect(uint32_t npad_id);   // DisconnectNpad: its controller leaves until the next run

// The readable side of npad id's style-set update event (a new reference); NULL for an id hid has no npad for.
KObject *hid_npad_style_event(uint32_t npad_id);
int hid_npad_index(uint32_t npad_id);   // the shared-memory npad index (No1..No8 0..7, Handheld 8, Other 9), -1 none

// Stops the sampling thread (at exit) and logs what was sampled.
void hid_report(void);
