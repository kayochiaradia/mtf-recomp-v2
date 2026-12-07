// The video area: nn::codec's video decoders, their image pools and sync handles, decoded on the host through the
// VideoDecoder seam (decision 0009). doc: docs/dev/reference/movies.md
//
// The composition root registers the overrides before the boot, sets the pools' write hook (the graphics front end)
// and asks for the report at exit.
#pragma once
#include "loader/override.h"

extern const OvrEntry ov_codec_entries[], ov_pool_entries[], ov_syncpt_entries[];
extern const int ov_codec_count, ov_pool_count, ov_syncpt_count;

void video_register(void);   // adds the three tables to the SDK-override registry
void video_report(void);     // the decoders and pools, to the log

void ov_pool_reads(uint64_t *nv12, uint64_t *rgba);   // ReadDecoderOutputImage* calls so far (ov_pool.c)
