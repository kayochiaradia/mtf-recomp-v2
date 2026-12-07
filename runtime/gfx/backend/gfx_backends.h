// The back ends this build has, and the capture decorator. doc: docs/dev/reference/gfx-backend.md
#pragma once
#include "nvn/gfx_backend.h"

extern const GfxBackend gfx_null_backend;   // gfx_null.c

// The capture decorator (gfx_capture.c): writes everything the front end hands the back end, for the first frames
// presents, to path, then forwards it to inner. Returns the decorator (a static object: one capture a run).
const GfxBackend *gfx_capture_wrap(const GfxBackend *inner, const char *path, uint64_t frames);
