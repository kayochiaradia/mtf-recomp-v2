// Replay-thread observations. Snapshot handles and subresources, never pointers into the texture table.
// doc: docs/dev/reference/vk-backend.md#recognising-a-view
#pragma once
#include "vk_view.h"

typedef enum {
    VIEW_OK, VIEW_ATTACHMENT, VIEW_SEQUENCE, VIEW_LATER_WRITE, VIEW_WINDOW_READ, VIEW_CROP, VIEW_TRANSFER,
    VIEW_RETIRED, VIEW_FORMAT, VIEW_REASON_COUNT
} ViewRefusal;

int vk_view_observing(void);
void vk_view_start(const char *setting);
void vk_view_refuse(ViewRefusal reason);
// Called once per present, including invalid presents. A true result recorded the complete crop into dst.
int vk_view_present(VkCommandBuffer cb, uint64_t submission, ViewSurface window, ViewSurface dst);
// Stage 4 scene producer, on the replay thread before post-processing. Output is consumed only on success.
int vk_view_scene_size(VkExtent2D output, VkExtent2D *render);
int vk_view_scene(VkCommandBuffer cb, const ViewInput *view);
void vk_view_stop(void);
typedef struct {
    uint64_t scene, inset, copies, untouched[VIEW_REASON_COUNT];
} ViewCounts;
ViewCounts vk_view_counts(void);
