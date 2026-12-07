// The replayer: a capture file (.nvncap) played through a back end without the game. doc: docs/dev/reference/replay.md
#pragma once
#include <stdint.h>

#include "nvn/gfx_backend.h"

// The front end's part for the back end while a capture plays (gfx_host_set before the back end is made).
const GfxHost *replay_host(void);
typedef struct {
    uint64_t frames;          // stop after this many presents (0: the whole file)
    int paced;                // keep the capture's display times (60 Hz); 0: as fast as the back end goes
} ReplayOptions;
typedef struct {
    uint64_t frames, submits, records, memory_bytes, drains, texels;
    double seconds;
} ReplayStats;
// Plays path through be, then be->finish(). 0 on success; 1 with why filled (a bad file, a build mismatch).
int replay_run(const char *path, const GfxBackend *be, const ReplayOptions *o, ReplayStats *st, char *why, unsigned cap);
