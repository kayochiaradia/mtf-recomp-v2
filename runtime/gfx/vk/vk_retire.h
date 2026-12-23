// Objects the replay thread lets go while a job it recorded may still use them: kept until the completion thread has
// seen that job finish, then destroyed there. Nothing here waits for the GPU.
// doc: docs/dev/reference/vk-memory.md#objects-let-go-during-a-job
#pragma once
#include "vk_post.h"

// fn(arg) once `job` has completed: at once when it already has (0: no job used it), otherwise on the completion
// thread. `job` may be the one being recorded.
void vk_retire_call(void (*fn)(void *), void *arg, uint64_t job);
// The same for an image, a buffer and a view; the caller's handle is emptied at once.
void vk_retire_image(VkPostImage *image, uint64_t job);
void vk_retire_buffer(VkBuf *buffer, uint64_t job);
void vk_retire_view(VkImageView *view, uint64_t job);
// Completion thread (vk_sync.c), after each job: what jobs up to `completed` used goes. UINT64_MAX at the end of the
// back end, the GPU idle: everything goes, and what is let go after it goes at once.
void vk_retire_collect(uint64_t completed);
void vk_retire_restart(void);   // vk_sync_start: the jobs of a back end made again count from 1
uint32_t vk_retire_pending(void);   // for the self-tests and the end-of-run line
// vk_sync_stop, after the last collect: how many were kept for a job, destroyed when it completed, and left (0)
void vk_retire_report(void);
