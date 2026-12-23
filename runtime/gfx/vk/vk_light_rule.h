// The light replay's rule: which commands of a step of the game without a picture the replay leaves out, decided from
// what the game drew in the steps before. Pure (no Vulkan, no globals): the replay thread owns every LightTarget, one
// in each texture (vk_tex.c), and asks here (vk_light.c).
// doc: docs/dev/reference/frame-pipeline.md#light-replay
#pragma once
#include <stdint.h>

// A target the game drew into in each of the LIGHT_WINDOW steps before is one it draws every step: the next picture
// draws it again, so a step without a picture may leave its draws out (frame-pipeline.md#the-16-step-window).
enum { LIGHT_WINDOW = 16 };

typedef struct LightTarget {
    uint64_t drawn;   // the last step of the game that drew into it (0: none yet)
    uint32_t run;     // how many steps in a row, up to `drawn`, drew into it
    uint64_t left;    // the last step in which the replay left a write into it out (0: none)
    uint64_t wrote;   // the last step in which the replay ran a write into it (0: none)
    int shown;        // the window presented it: a picture the game draws again whole before showing it
} LightTarget;

// The game drew into t in step (every job, with a picture or without; step 0, a capture's, is not counted).
void light_drawn(LightTarget *t, uint64_t step);
// How many steps in a row right before step drew into t (0: the step before did not).
uint32_t light_run_before(const LightTarget *t, uint64_t step);
// Drawn every step: drawn in each of the LIGHT_WINDOW steps before step, and not a picture of the window.
int light_steady(const LightTarget *t, uint64_t step);

// 1 when a draw of step into t[0..n) joins a target drawn every step to one on its way there (drawn in the step before
// too, not yet in 16): the game came back to a scene it had left (a pause, a load) whose targets it drew meanwhile only
// in part. Leaving draws out by target would then leave half a scene, so the steps up to the next are replayed whole.
int light_settling(const LightTarget *const *t, int n, uint64_t step);
// A draw of a step without a picture into the targets t[0..n) (light_drawn already called for each in this step), by a
// program that writes storage (1), does not (0) or is not known yet (-1). 1: leave it out. It runs when the program
// writes memory beyond its targets, or when a target the window does not show is one the game does not draw every
// step (a one-shot texture, a cadence of its own). *mixed is set when it runs for such a target though another of its
// targets is drawn every step.
int light_leave_draw(const LightTarget *const *t, int n, uint64_t step, int writes_storage, int *mixed);
// A clear of t in a step without a picture: 1 to leave it out (t drawn every step, or one of the window's pictures).
int light_leave_clear(const LightTarget *t, uint64_t step);
// What a dispatch of a step without a picture reads in t is not what the whole step would give it: t is drawn every
// step (its draws are left out in such a step), or the replay's last write into it was left out.
int light_frozen(const LightTarget *t, uint64_t step);
// The replay left a write into t out in step, or ran one.
void light_left(LightTarget *t, uint64_t step);
void light_wrote(LightTarget *t, uint64_t step);
