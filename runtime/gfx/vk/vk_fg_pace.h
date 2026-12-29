// Frame generation's two clock rules: how many pictures a game frame gets, and when each is shown. Pure arithmetic on
// host nanoseconds, shared by the present thread and the self-tests. doc: docs/dev/reference/vk-framegen.md#how-many
#pragma once
#include <stdint.h>

enum { VK_FG_OFF = 0, VK_FG_AUTO = 1, VK_FG_MAX = 4 };   // 2..VK_FG_MAX: that many pictures per game frame

int vk_fg_parse(const char *value);   // off, auto, 2, 3, 4; another value says so and is off

typedef struct {
    uint64_t last_ns, step[5];   // the game's last present calls: their intervals
    unsigned count;
} VkFgInterval;
// The game's frame interval after a frame presented at t (the median of the last five), 0 until three are known. A gap
// over 100 ms (loading, pause) or a clock that went back starts over.
uint64_t vk_fg_interval(VkFgInterval *i, uint64_t t);
// That interval, at least the one the game was asked for: a few pictures early are not a faster game. 0 stays 0.
uint64_t vk_fg_steady(uint64_t interval, uint64_t asked);
uint64_t vk_fg_last_step(const VkFgInterval *i);   // the last interval itself, 0 after a start over

// Whether images that did not fit in the GPU's memory are asked for again: ten seconds after the last refusal.
int vk_fg_retry(uint64_t failed_ns, uint64_t now);

typedef struct { unsigned now, held; } VkFgRate;
// Pictures per game frame for this one, 1..VK_FG_MAX: at most what was asked, what the display can show at the game's
// rate and what the swapchain has room for. Lower at once, higher only after 30 frames that all allow it.
unsigned vk_fg_factor(VkFgRate *r, int want, uint64_t interval_ns, uint32_t refresh_mhz, unsigned room);

// When the first picture of a game frame is shown. last: when the frame before was due (0: none); step: the interval
// over the factor; ideal: when the picture could have been shown at the earliest; now: the earliest left.
uint64_t vk_fg_first(uint64_t last, uint64_t step, uint64_t ideal, uint64_t now);

// How evenly the pictures reached the display, for the run's log.
typedef struct {
    uint64_t last_ns, n, sum_ns, off_ns, over;   // off: distance of each interval from the one meant; over: past 1 ms
} VkFgShown;
void vk_fg_shown(VkFgShown *s, uint64_t now, uint64_t step);
void vk_fg_shown_break(VkFgShown *s);   // the next picture follows none of these
void vk_fg_shown_log(const VkFgShown *s);
