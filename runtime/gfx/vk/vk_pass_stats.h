// --vk-pass-stats: draws, replay time and GPU time of each kind of render pass, told apart by its targets.
// doc: docs/dev/reference/vk-backend.md#time-per-kind-of-pass
#pragma once
#include "vk_exec.h"

extern int vk_pass_stats_on;   // every call below is made only when it is set
// Replay thread.
void vk_pass_job(uint64_t begun_ns);   // a submission's recording begins (its time), 0: ends
void vk_pass_open(const VkRec *r, uint32_t w, uint32_t h, uint32_t layers);   // just before the pass begins
void vk_pass_close(const VkRec *r);    // after it, its motion draws and its barrier
void vk_pass_frame(void);              // a present's job is recorded: the frame's passes counted by position
void vk_pass_sample(const VkTexView *v);   // a draw of the open pass binds this texture or image
void vk_pass_report(void);                 // a counter report, value report or event

void vk_pass_done(VkJob *j);   // completion thread: its timestamps are read
void vk_pass_start(void);
void vk_pass_log(void);        // the threads are joined, the GPU is idle
