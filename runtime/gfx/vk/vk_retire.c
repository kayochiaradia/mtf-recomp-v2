// Objects the replay thread lets go while a job it recorded may still use them (scratch images of the scene, SMAA,
// the reduced targets, the object vectors when their size changes or their effect is switched off).
// doc: docs/dev/reference/vk-memory.md#objects-let-go-during-a-job
//
// Why. Each of those modules used to wait for the last job that used its images (vk_sync_wait) on the replay thread
// before destroying them. The replay thread records the jobs, so a wait for the job being recorded never ended
// (SMAA's release after GTAO was switched off, review 2026-12-20), and every other wait stalled recording until the
// GPU caught up. The shape is mkw-recomp's deferred destruction (runtime/gfx/vk/mem/vk_mem_upload.c, vk_defer_image,
// vk_defer_view, vk_defer_buffer, vk_defer_call @ 97364a25, MIT): a list of what was let go, each with the
// submission that may still use it, collected when that submission completes. Our code: one kind (a call) carries
// the image, buffer and view cases, and the collection runs on this tree's completion thread (vk_sync.c).
//
// Lock: g_lock (this file), taken alone; never held while destroying (vk_mem.c takes its own lock).
#include <stdlib.h>
#include <string.h>

#include "vk_retire.h"

typedef struct {
    void (*fn)(void *);
    void *arg;
    uint64_t job;
} Retired;

static PlatMutex g_lock;
static Retired *g_list;
static uint32_t g_n, g_cap;
static uint64_t g_finished;   // the newest job the completion thread has collected for
static uint64_t g_kept, g_destroyed, g_at_once;   // the run's counts (g_lock)

void vk_retire_call(void (*fn)(void *), void *arg, uint64_t job) {
    plat_mutex_lock(&g_lock);
    if (job <= g_finished) {
        g_at_once++;
        plat_mutex_unlock(&g_lock);
        fn(arg);
        return;
    }
    if (g_n == g_cap) {
        uint32_t cap = g_cap ? g_cap * 2 : 16;
        Retired *list = realloc(g_list, cap * sizeof *list);
        if (!list) rt_fatal("vk: out of host memory for the objects let go");
        g_list = list, g_cap = cap;
    }
    g_list[g_n++] = (Retired){fn, arg, job};
    g_kept++;
    plat_mutex_unlock(&g_lock);
}

void vk_retire_collect(uint64_t completed) {
    enum { BATCH = 32 };
    for (;;) {
        Retired done[BATCH];
        uint32_t n = 0;
        plat_mutex_lock(&g_lock);
        if (completed > g_finished) g_finished = completed;
        for (uint32_t i = 0; i < g_n && n < BATCH;) {
            if (g_list[i].job > completed) {
                i++;
                continue;
            }
            done[n++] = g_list[i];
            g_list[i] = g_list[--g_n];
            g_destroyed++;
        }
        plat_mutex_unlock(&g_lock);
        for (uint32_t i = 0; i < n; i++) done[i].fn(done[i].arg);   // outside the lock
        if (n < BATCH) return;
    }
}

void vk_retire_restart(void) {
    plat_mutex_lock(&g_lock);
    if (g_n) rt_log("vk retire: %u objects let go by the last back end were never destroyed", g_n);
    g_n = 0, g_finished = 0, g_kept = g_destroyed = g_at_once = 0;
    plat_mutex_unlock(&g_lock);
}

void vk_retire_report(void) {
    plat_mutex_lock(&g_lock);
    if (g_kept || g_at_once)
        rt_log("vk retire: %llu objects kept for a job that could still use them, %llu destroyed when it completed, %u "
               "left; %llu let go after their job and destroyed at once", (unsigned long long)g_kept,
               (unsigned long long)g_destroyed, g_n, (unsigned long long)g_at_once);
    plat_mutex_unlock(&g_lock);
}

uint32_t vk_retire_pending(void) {
    plat_mutex_lock(&g_lock);
    uint32_t n = g_n;
    plat_mutex_unlock(&g_lock);
    return n;
}

static void *copy(const void *from, size_t size) {
    void *to = malloc(size);
    if (!to) rt_fatal("vk: out of host memory for the objects let go");
    memcpy(to, from, size);
    return to;
}

static void free_image(void *arg) {
    vk_post_free(arg);
    free(arg);
}

static void free_buffer(void *arg) {
    vk_buf_free(arg);
    free(arg);
}

static void free_view(void *arg) {
    vkDestroyImageView(g_vk.dev, *(VkImageView *)arg, NULL);
    free(arg);
}

void vk_retire_image(VkPostImage *image, uint64_t job) {
    if (image->img || image->view || image->alloc.mem) vk_retire_call(free_image, copy(image, sizeof *image), job);
    *image = (VkPostImage){0};
}

void vk_retire_buffer(VkBuf *buffer, uint64_t job) {
    if (buffer->buf || buffer->a.mem) vk_retire_call(free_buffer, copy(buffer, sizeof *buffer), job);
    *buffer = (VkBuf){0};
}

void vk_retire_view(VkImageView *view, uint64_t job) {
    if (*view) vk_retire_call(free_view, copy(view, sizeof *view), job);
    *view = VK_NULL_HANDLE;
}
