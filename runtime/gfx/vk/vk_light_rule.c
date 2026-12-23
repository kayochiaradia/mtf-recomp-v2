// The light replay's rule (vk_light_rule.h). Measured on qGrass in investigation D and packet E
// (frame-pipeline.md#runs-of-steps-without-a-picture).
// doc: docs/dev/reference/frame-pipeline.md#light-replay
#include "vk_light_rule.h"

void light_drawn(LightTarget *t, uint64_t step) {
    if (!t || !step || t->drawn == step) return;
    t->run = t->drawn + 1 == step ? t->run + 1 : 1;
    t->drawn = step;
}

uint32_t light_run_before(const LightTarget *t, uint64_t step) {
    if (!t || !step || !t->drawn) return 0;
    if (t->drawn == step) return t->run - 1;   // the run counts this step: the steps before it are one fewer
    return t->drawn + 1 == step ? t->run : 0;
}

// doc: docs/dev/reference/frame-pipeline.md#the-16-step-window
int light_steady(const LightTarget *t, uint64_t step) {
    return t && !t->shown && light_run_before(t, step) >= LIGHT_WINDOW;
}

// doc: docs/dev/reference/frame-pipeline.md#a-scene-the-game-comes-back-to
int light_settling(const LightTarget *const *t, int n, uint64_t step) {
    int steady = 0, growing = 0;
    for (int i = 0; i < n; i++) {
        if (!t[i] || t[i]->shown) continue;
        if (light_steady(t[i], step)) steady = 1;
        else if (light_run_before(t[i], step)) growing = 1;   // a one-shot target, or one drawn every other step: 0
    }
    return steady && growing;
}

// doc: docs/dev/reference/frame-pipeline.md#light-replay
int light_leave_draw(const LightTarget *const *t, int n, uint64_t step, int writes_storage, int *mixed) {
    *mixed = 0;
    if (writes_storage) return 0;   // writes memory beyond its targets (or not known yet): in doubt, run
    int steady = 0, occasional = 0;
    for (int i = 0; i < n; i++) {
        if (!t[i] || t[i]->shown) continue;
        if (light_steady(t[i], step)) steady = 1;
        else occasional = 1;
    }
    // A target occasional: the next picture may not draw it again (a one-shot texture; a set of small targets drawn every
    // other step only), so what this draw leaves in it may be all it ever gets: run, also when another target of the
    // draw is steady (counted: `mixed`).
    *mixed = occasional && steady;
    return !occasional;
}

// doc: docs/dev/reference/frame-pipeline.md#light-replay
int light_leave_clear(const LightTarget *t, uint64_t step) { return t && (t->shown || light_steady(t, step)); }

// doc: docs/dev/reference/frame-pipeline.md#light-replay
int light_frozen(const LightTarget *t, uint64_t step) {
    if (!t) return 0;
    if (t->left && t->left >= t->wrote) return 1;   // the last write left out (in this step: a later run one is partial)
    return light_steady(t, step);   // its draws of this step are, or will be, left out: the last picture's content
}

void light_left(LightTarget *t, uint64_t step) {
    if (t) t->left = step;
}

void light_wrote(LightTarget *t, uint64_t step) {
    if (t) t->wrote = step;
}
