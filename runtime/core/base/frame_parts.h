// Where a frame's time went, for the performance monitor's Breakdown: on the thread that presents, from one present to
// the next, its own work, its calls into the renderer and its waits by what they wait for; beside it the replay
// thread's work, its waits for a picture slot and its idle time over the same span. While the monitor does not show
// them a wait costs one flag read. doc: docs/dev/reference/perf-monitor.md#the-frames-parts
#pragma once
#include <stdint.h>

// The parts of the presenting thread's frame, in the order they are drawn; they add up to the frame's time.
enum {
    FRAME_GAME,           // the rest: the game's own code on that thread
    FRAME_RENDERER,       // inside the back end's submit and present, less the waits there
    FRAME_WAIT_THREADS,   // asleep in the console's kernel until another of the game's threads wakes it
    FRAME_WAIT_RENDER,    // for work the replay thread had not submitted yet
    FRAME_WAIT_GPU,       // for work submitted that the GPU had not finished
    FRAME_PACING,         // the frame's turn: the display's slot, the frame rate cap, the game's own sleeps
    FRAME_PARTS
};
// The replay thread's frame, and its queue submissions (a share of its work, for the Dev lines).
enum { REPLAY_WORK, REPLAY_SLOT, REPLAY_IDLE, REPLAY_PARTS, REPLAY_SUBMIT = REPLAY_IDLE };

typedef struct {
    uint32_t part_us[FRAME_PARTS], replay_us[REPLAY_PARTS];
} FrameParts;

void frame_parts_enable(int on);
uint64_t frame_parts_clock(void);                  // now, or 0 while off: the start given to the calls below
void frame_parts_wait(int part, uint64_t since);   // the calling thread waited from `since` (0: nothing) until now
// The same for a wait of `ns` that holds the whole game back whichever thread makes it (a GPU fence, the frame rate
// cap): made by another thread than the presenting one, it names what that one was waiting for.
void frame_parts_wait_shared(int part, uint64_t ns);
uint64_t frame_parts_enter(void);                  // the renderer entered by the calling thread, and left
void frame_parts_leave(uint64_t entered);
void frame_parts_replay(int kind, uint64_t ns);    // REPLAY_WORK (the slot waits inside it included), _SLOT, _SUBMIT
uint64_t frame_parts_replay_total(int kind);
// At a present, on the thread that makes it: the parts of the `gap_ns` since the last one. 0 and all zero for the
// first one of a thread or since the monitor asked. One present at a time.
int frame_parts_present(uint64_t gap_ns, FrameParts *out);
// The split itself, for the self-tests: waits longer than the frame (begun before it) are scaled to it; what other
// threads waited for (shared) is taken from FRAME_WAIT_THREADS as far as that goes; FRAME_GAME is the rest.
void frame_parts_split(uint64_t gap_ns, const uint64_t own[FRAME_PARTS], const uint64_t shared[FRAME_PARTS],
                       uint64_t replay_work, uint64_t replay_slot, FrameParts *out);
