// The light replay of steps without a picture: a step of the game that shows no picture is replayed without the work
// the next picture draws again, so it costs the GPU almost nothing. The rule is vk_light_rule.c; this file applies it
// to the replay's commands (replay thread) and keeps the run's counts and the census (MTF_DIAG_LIGHT_LOG).
// doc: docs/dev/reference/frame-pipeline.md#light-replay
#pragma once
#include "vk_exec.h"

// A job's recording starts: r->light is set when its commands belong to a step without a picture.
void vk_light_job(VkRec *r);
// A draw about to be recorded with the current render targets and program: 1 to leave it out. Every job notes here
// which targets the game draws into in which step (what the rule reads).
int vk_light_draw(VkRec *r);
// A clear of texture v (a render target's ClearColor or ClearDepthStencil, or a ClearTexture): 1 to leave it out.
int vk_light_clear(VkRec *r, const VkTexView *v);
// A texture a dispatch binds (vk_exec_bind.c; written: a storage image it writes). In a step without a picture
// r->light_stale is set when what v's texture holds is not what the whole step would have left in it.
void vk_light_bound(VkRec *r, const VkTexView *v, int written);
// After a dispatch's bindings: 1 to leave it out (a step without a picture, a binding stale). Its outputs keep the last
// picture's values, and a later dispatch of the step that reads them is left out too.
int vk_light_dispatch(VkRec *r);
// The census (MTF_DIAG_LIGHT_LOG, a diagnostic): every other command of a job, while vk_light_census is set.
extern int vk_light_census;
void vk_light_op(const VkRec *r, const NvnOp *op, const uint64_t *w);
// The census: a texture sampled by a draw that runs (vk_exec_bind.c). Counted, and logged once a texture, when the
// replay's last write into it was left out: what the light replay got wrong, if anything.
void vk_light_read(const VkRec *r, const VkTexView *v);
// The end of the run: the counts in the log, the census file closed.
void vk_light_finish(void);
