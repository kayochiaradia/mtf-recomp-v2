// Native sync handles of the decoder service, and the sync point events that wait on them.
// doc: docs/dev/reference/movies.md#sync-handles
//
// What the console does: nn::gs::NativeSyncHandle (16 bytes) names a host1x sync point and a threshold; the video
// decoder hands one out with each output buffer (Register, Release) and the sync point reaches it when a picture is in
// the buffer. nn::syncpt::sdk's sync point events become signalled when their handle is reached; nn::gs::TryWaitNativeSync
// asks without waiting. The handle's contents are the driver's business: the game only passes them back.
// What we do: the handles are ours, 16 bytes {magic "MTFS", decoder id, buffer index, generation}, made by the
// decoder (decoder.c) each time it takes a buffer to fill. A handle is reached once its buffer was filled in that
// generation, or given out again since (a later generation), or once its decoder is finalized. The all-zero handle
// (nn::gs::EmptyNativeSyncHandle) is reached. This table is the one place that knows the state; the decoder only
// reports it (nsync_set, nsync_forget).
#pragma once
#include <stdint.h>

#include "kernel/kernel.h"

#define NSYNC_BYTES 16
#define NSYNC_MAGIC 0x5346544du   // "MTFS"

void nsync_make(uint8_t out[NSYNC_BYTES], uint32_t decoder, uint32_t index, uint32_t gen);
// 1: the handle is ours (or empty) and *reached says whether it is reached; 0: not a handle this runtime made.
int nsync_query(const uint8_t h[NSYNC_BYTES], int *reached);

// The decoder's report: buffer index of decoder now holds generation gen, filled or not. Signals the sync point events
// armed on a handle this reaches. Any thread.
void nsync_set(uint32_t decoder, uint32_t index, uint32_t gen, int filled);
void nsync_forget(uint32_t decoder);   // the decoder is gone: all its handles are reached

// Sync point events: a slot holding a kernel event (which the syncpt override binds to the guest's SystemEventType);
// the slot takes over the caller's reference and drops it when freed.
// arm: the event is signalled when h is reached (at once when it already is); cancel: disarmed and cleared.
// -1 / 0 when every slot is in use or h is not ours.
int nsync_event_new(KObject *ev);
void nsync_event_free(int slot);
int nsync_event_arm(int slot, const uint8_t h[NSYNC_BYTES]);
void nsync_event_cancel(int slot);
int nsync_event_count(void);   // slots in use (tests, report)
