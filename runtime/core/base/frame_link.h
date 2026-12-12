// Observation of input, guest steps, recorder jobs and flips. doc: docs/dev/reference/frame-pipeline.md#frame-link
#pragma once
#include <stdint.h>
#include <stdio.h>

typedef struct {
    uint64_t step, frame;
    int uncertain;
    uint64_t latency;   // provider session at the start of this picture
    int paced;           // LAT_CONSOLE, LAT_DISPLAY_SLOT or LAT_DRIVER_WAIT
    int new_phase;       // the NVN display clock restarted at this present
} FrameLink;

typedef struct {
    const char *event;
    FrameLink link;
    uint64_t ns, job, slot_ns, generation, sample, buttons;
    uint32_t pad, style, part, image;
    uint64_t gpu_ns, window_frame;
} FrameLinkEvent;

// Set once before guest threads start. Pass ownership of the stream to the writer.
int frame_link_start(FILE *out, uint64_t (*now)(void));
// Pending rows on the calling producer (for a synthetic clock running faster than disk).
uint64_t frame_link_buffered(void);
void frame_link_finish(void);
extern int frame_link_enabled;
#define FRAME_LINK_ON() __builtin_expect(__atomic_load_n(&frame_link_enabled, __ATOMIC_ACQUIRE), 0)
// The picture's context is also carried while a driver latency session needs the frame id (latency.md#frame-ownership);
// the diagnostic's own flag above stays what it was, written only by frame_link_start and frame_link_finish.
extern int frame_link_latency;
#define FRAME_CONTEXT_ON() (FRAME_LINK_ON() || __builtin_expect(__atomic_load_n(&frame_link_latency, __ATOMIC_ACQUIRE), 0))
void frame_link_input(void);          // the game's first pad read of a step (the driver's input marker)
void frame_link_event(FrameLinkEvent e);
void frame_link_leave(void);
void frame_link_step(void);
void frame_link_draw(void);
void frame_link_skip(void);
FrameLink frame_link_context(void);
uint64_t frame_link_queue_call(FrameLink *link, int background, uint64_t ns);
FrameLink frame_link_queue(uint64_t job, uint64_t ns);
void frame_link_parts(FrameLink link, uint64_t job, int pre, uint64_t ns);
// Presentation-thread observations, including swapchain replacement and re-showing an earlier picture.
void frame_link_swapchain(void);
uint64_t frame_link_generation(void);
void frame_link_flip(FrameLink link, uint64_t job, uint64_t slot, uint32_t image,
                     uint64_t window_frame, int success, uint64_t start, uint64_t end);
FrameLink frame_link_picture(FrameLink acquired, uint64_t slot_ns);
void frame_link_read(uint32_t pad, uint32_t style, uint64_t sample, uint64_t buttons, uint64_t ns);
