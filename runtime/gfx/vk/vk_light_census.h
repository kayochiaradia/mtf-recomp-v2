// Between vk_light.c (the light replay) and vk_light_census.c (its census, MTF_DIAG_LIGHT_LOG): what the replay tells
// the census while vk_light_census is set (replay thread). doc: docs/dev/reference/frame-pipeline.md#light-replay
#pragma once
#include "vk_light.h"
#include "vk_light_rule.h"

// The census file opened (from the light replay's first job); 0: it could not be, the run goes on without it.
int light_census_open(const char *path);
// A job of `step` begins: a new step writes the row of the one before.
void light_census_job(uint64_t step, int no_picture);
// A draw into the targets whose first is v (t its rule state, NULL: no target): its census target, -1 none.
int light_census_draw(const VkTexView *v, const LightTarget *t, uint64_t step);
// What the rule did with a draw of a step without a picture: kept (into targets not drawn every step, or a program
// that writes storage; mixed: also into one drawn every step), or left out (target: light_census_draw's).
void light_census_kept(int storage, int mixed);
void light_census_left(int target);
void light_census_clear_left(void);
// A dispatch left out: counted, and named once by program and texture (why the rule left it out).
void light_census_dispatch_left(const VkRec *r, uint64_t step);
// The end of the run: the last row written, the file closed, the census's end lines.
void light_census_finish(void);
