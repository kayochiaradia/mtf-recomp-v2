// The run's frame log and its bounds (frames.c). doc: docs/dev/reference/frame-pipeline.md#measuring-a-run
#pragma once
#include <stdint.h>

void frames_start(void);                                    // opens <log>-frames.tsv, reads --frames and --seconds
void frames_on_present(uint64_t frames, uint64_t display_ns);   // the front end's present hook; may end the run
void frames_report(void);                                   // the summary, in the log (the exit hook)
