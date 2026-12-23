// The settings of steps without a picture: game-speed (realtime or per-frame), frame-rate-cap (30, 60, or a rate above
// 60 the match runs at) and background-30, read as the table checks them and watched (all apply live).
// doc: docs/dev/reference/frame-pipeline.md#steps-without-a-picture
#pragma once
#include <stdint.h>

// The composition root: the settings read and watched.
void step_settings_watch(void);
// game-speed = realtime (1) or per-frame (0). Any thread.
int step_settings_realtime(void);
// frame-rate-cap: 30, 60 or one of the rates above 60 the menu lists, at most what the display shows
// (step_settings_display), frame generation and background-30 allow. Any thread.
int step_settings_cap(void);
// The window's display, when each picture waits for a refresh of its own (V-Sync): its rate in mHz; 0: no such limit.
// Any thread. doc: docs/dev/reference/frame-pipeline.md#the-displays-limit
void step_settings_display(uint32_t refresh_mhz);
// Frame generation: up to `pictures` a game frame (0 or 1: off) on a display of this rate (mHz, 0 unknown). The match
// leaves the made ones their refreshes. Any thread. doc: docs/dev/reference/vk-framegen.md#the-games-rate
void step_settings_framegen(uint32_t refresh_mhz, int pictures);
// The most steps a second that leave room for them, never under 60; 0: no room even at 60, or nothing to make. Pure.
int step_settings_share(uint32_t refresh_mhz, int pictures);
// The cap with a display's limit (whole pictures a second, 0: none). Pure.
int step_settings_limited(int cap, int display);
// A match with another PC is on (1) or over (0): at most 60, as the game's protocol counts its steps. Any thread.
// doc: docs/dev/reference/frame-pipeline.md#with-another-pc
void step_settings_session(int active);
// The cap with background-30 (`on`): at most 30 while a window is open and has no focus. Pure.
// doc: docs/dev/reference/frame-pipeline.md#in-the-background
int step_settings_away(int cap, int on, int window_open, int focused);
// A cap's interval at 60: 2 at 30, else 1. Pure.
int step_settings_floor(int cap);
// The caps above 60 (the match's ladder, step_policy_cap): frame-rate-cap's row, the one list of the caps. Their
// count; *out points at them.
int step_settings_rates(const int **out);
