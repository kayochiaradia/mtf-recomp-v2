// What the queue, sync and window files share: fences, the submission lock, presenting. doc: docs/dev/reference/frame-pipeline.md
#pragma once
#include "gfx_backend.h"
#include "nvn_obj.h"

// One lock orders every call into the back end that has an order: submit, fence, present (gfx_backend.h).
void nvn_work_lock(void);
void nvn_work_unlock(void);

// ---- syncs (nvn_sync.c)
// Fences s at the back end's value (submissions so far) and wakes its waiters. Lock held.
void nvn_sync_fence(NvnSync *s, uint64_t value);
// The live sync of a serial (a recorded FenceSync names its sync by serial); NULL when finalized since.
NvnSync *nvn_sync_by_serial(uint64_t serial);

// ---- windows (nvn_window.c)
// nvnQueuePresentTexture's work: the texture index of the window goes to the display; returns its display time.
// Lock held.
uint64_t nvn_window_present(uint64_t queue_serial, const void *window, int index);
uint64_t nvn_window_frames(void);   // presents so far, every window
void nvn_window_report(void);
// After a present, outside the lock: the composition root's hook (nvn_front.h).
void nvn_present_done(uint64_t frames, uint64_t display_ns);

// ---- shaders (nvn_shader.c)
void nvn_shader_report(void);
const GfxShader *nvn_shader(uint64_t id);
uint64_t nvn_shader_count(void);
