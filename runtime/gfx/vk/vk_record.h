// The recorder thread: makes the Vulkan calls the replay records into its command buffer.
// doc: docs/dev/reference/vk-backend.md#the-recorder-thread
#pragma once
#include "vk_load.h"

// Every vkCmd* pointer of vk_fns.inc now queues its call when the command buffer is the one being recorded, and makes
// it at once for any other. After vk_load_device, with vk-recorder on. 0 when the thread cannot start.
int vk_record_start(void);
void vk_record_stop(void);                 // joins the thread and gives the pointers back; logs the run's counts
// The replay thread: calls into cb are queued from begin to end. end returns once every one of them was made.
void vk_record_begin(VkCommandBuffer cb);
void vk_record_end(void);
// Code that is given cb and records with entry points of its own (a vendor's upscaler) runs between hold and release:
// what is queued is made first, and the vkCmd* calls in between are made at once.
void vk_record_hold(VkCommandBuffer cb);
void vk_record_release(VkCommandBuffer cb);
uint64_t vk_record_calls(void);            // calls the thread made since vk_record_start (self-tests)
// Descriptor calls since vk_record_start in small packets; *wrong: those --vk-record-compact 2 found different.
uint64_t vk_record_small(uint64_t *wrong);
// The recorder's wait before it sleeps: *word once it is not `seen`, or `seen` after us microseconds (0: 1024 pauses).
uint64_t vk_record_poll(const uint64_t *word, uint64_t seen, uint32_t us);
