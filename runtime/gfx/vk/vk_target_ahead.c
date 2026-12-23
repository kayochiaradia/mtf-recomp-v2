// Large depth targets made ahead of their first pass. doc: docs/dev/reference/vk-formats.md#large-depth-targets
//
// A court's first picture makes its shadow maps (7168x7168 with 4 levels: 274 MB; 3584x3584 twice) on the replay
// thread, and binding that much new memory waits for the system's paging. The game describes them about 20 ms before
// that picture: a thread of its own makes the empty images in between. (The small ones: vk_tex_prefetch.c, depth.)
// Only the image's description crosses threads, the one make_tex would use (vk_tex_image_info), so a taken image is
// the image the replay thread would have made. Never g_lock across a Vulkan call.
#include "vk_target_ahead.h"

#include <string.h>

#include "base/cfg.h"
#include "nvn/nvn.h"
#include "platform/platform.h"

enum { SLOTS = 16, AGE = 120, SMALL = 256, VRAM_PERCENT = 70 };
enum { FREE, WAITING, MAKING, READY };
typedef struct {
    int state;
    uint64_t gpu, order, at;   // order: made in the order they were described; at: the present count then
    VkImageCreateInfo ci;
    VkImage image;
    VkAlloc memory;
} Target;

static PlatMutex g_lock;
static PlatCond g_work, g_done;
static Target g_t[SLOTS];
static PlatThread *g_thread;
static int g_on, g_stop, g_hold;
static uint64_t g_order, g_presents, g_cap, g_test_cap;
static uint32_t g_test_age;
static VkTargetAhead g_c;

static int same_image(const VkImageCreateInfo *a, const VkImageCreateInfo *b) {
    return a->flags == b->flags && a->imageType == b->imageType && a->format == b->format &&
           a->extent.width == b->extent.width && a->extent.height == b->extent.height &&
           a->extent.depth == b->extent.depth && a->mipLevels == b->mipLevels && a->arrayLayers == b->arrayLayers &&
           a->samples == b->samples && a->tiling == b->tiling && a->usage == b->usage && !a->pNext && !b->pNext;
}

static int candidate(const NvnTexView *v) {
    const VkFmt *f = vk_format(v->d.format);
    return f->flags & VKF_DEPTH && v->d.target == NVN_TEXTURE_TARGET_2D && v->L.layers == 1 && v->L.size &&
           (v->d.width > SMALL || v->d.height > SMALL);
}

// Room for n more bytes: the reserve's own cap, and the device-local heaps' use under 70 % of the driver's budget.
static int room_for(uint64_t n, uint64_t held, uint64_t cap) {
    if (n > cap || held > cap - n) return 0;
    uint64_t usage[VK_MAX_MEMORY_HEAPS], budget[VK_MAX_MEMORY_HEAPS], u = n, b = 0;
    uint32_t heaps = vk_mem_budget(usage, budget);
    for (uint32_t h = 0; h < heaps; h++)
        if (g_vk.memp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) u += usage[h], b += budget[h];
    return !b || u <= b / 100 * VRAM_PERCENT;
}

static void release(Target *t) {
    if (t->image) vkDestroyImage(g_vk.dev, t->image, NULL);
    vk_mem_free(&t->memory);
    t->image = VK_NULL_HANDLE;
}

static int make(Target *t, uint64_t held, uint64_t cap) {
    if (!(t->ci.usage & VK_IMAGE_USAGE_SAMPLED_BIT) ||
        vkCreateImage(g_vk.dev, &t->ci, NULL, &t->image) != VK_SUCCESS) {
        t->image = VK_NULL_HANDLE;
        return 0;
    }
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(g_vk.dev, t->image, &r);
    return room_for(r.size, held, cap) &&
           vk_mem_alloc(&r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &t->memory, "texture") &&
           vkBindImageMemory(g_vk.dev, t->image, t->memory.mem, t->memory.off) == VK_SUCCESS;
}

static Target *next_waiting(void) {   // g_lock held
    Target *t = NULL;
    for (int i = 0; i < SLOTS && !g_hold; i++)
        if (g_t[i].state == WAITING && (!t || g_t[i].order < t->order)) t = &g_t[i];
    return t;
}

static void helper(void *arg) {
    (void)arg;
    vk_sync_thread_mark("vk-target-ahead");
    plat_mutex_lock(&g_lock);
    while (!g_stop) {
        Target *t = next_waiting();
        if (!t) {
            plat_cond_wait(&g_work, &g_lock);
            continue;
        }
        t->state = MAKING;   // only this thread touches t until it is READY or FREE
        uint64_t held = g_c.held, cap = g_test_cap ? g_test_cap : g_cap;
        plat_mutex_unlock(&g_lock);
        int ok = make(t, held, cap);
        if (!ok) release(t);
        plat_mutex_lock(&g_lock);
        t->state = ok ? READY : FREE;
        if (ok) {
            g_c.made++, g_c.held += t->memory.size;
            if (g_c.held > g_c.peak) g_c.peak = g_c.held;
        } else g_c.refused++;
        plat_cond_broadcast(&g_done);
    }
    plat_mutex_unlock(&g_lock);
}

void vk_target_ahead_note(const NvnTexView *v, int stored) {
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE) || stored || !candidate(v)) return;
    VkImageCreateInfo ci;
    if (!vk_tex_image_info(v, &ci)) return;
    plat_mutex_lock(&g_lock);
    Target *room = NULL;
    for (int i = 0; i < SLOTS; i++) {
        if (g_t[i].state == FREE) room = room ? room : &g_t[i];
        else if (g_t[i].gpu == v->gpu && same_image(&g_t[i].ci, &ci)) {   // another view of the same texture
            plat_mutex_unlock(&g_lock);
            return;
        }
    }
    if (room && !g_stop) {
        *room = (Target){.state = WAITING, .gpu = v->gpu, .order = ++g_order, .at = g_presents, .ci = ci};
        g_c.noted++;
        plat_cond_signal(&g_work);
    }
    plat_mutex_unlock(&g_lock);
}

int vk_target_ahead_take(const VkImageCreateInfo *ci, VkImage *image, VkAlloc *memory) {
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) return 0;
    int got = 0, waited = 0;
    plat_mutex_lock(&g_lock);
    for (;;) {
        Target *best = NULL;   // the furthest along of those that are this image
        for (int i = 0; i < SLOTS; i++)
            if (g_t[i].state != FREE && same_image(&g_t[i].ci, ci) && (!best || g_t[i].state > best->state))
                best = &g_t[i];
        if (!best) break;
        if (best->state == MAKING) {   // made twice would cost its memory twice
            g_c.waits += !waited, waited = 1;
            plat_cond_wait(&g_done, &g_lock);
            continue;
        }
        if (best->state == READY) {
            *image = best->image, *memory = best->memory, got = 1;
            g_c.taken++, g_c.held -= best->memory.size;
        } else g_c.late++;
        best->state = FREE;
        break;
    }
    plat_mutex_unlock(&g_lock);
    return got;
}

void vk_target_ahead_present(void) {
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) return;
    Target old = {0};   // one a present: giving memory back takes time too
    plat_mutex_lock(&g_lock);
    g_presents++;
    for (int i = 0; i < SLOTS && !old.state; i++) {
        Target *t = &g_t[i];
        if (t->state != READY || g_presents - t->at < (g_test_age ? g_test_age : AGE)) continue;
        old = *t, t->state = FREE;
        g_c.expired++, g_c.held -= old.memory.size;
    }
    plat_mutex_unlock(&g_lock);
    if (old.state) release(&old);
}

void vk_target_ahead_start(void) {
    g_c = (VkTargetAhead){0}, g_stop = 0, g_presents = g_order = 0;
    if (!cfg_int("vk-tex-prefetch")) return;
    uint64_t heap = 0;
    for (uint32_t i = 0; i < g_vk.memp.memoryHeapCount; i++)
        if (g_vk.memp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT && g_vk.memp.memoryHeaps[i].size > heap)
            heap = g_vk.memp.memoryHeaps[i].size;
    g_cap = heap / 16;
    g_thread = plat_thread_start(helper, NULL, 0, "vk-target-ahead");
    __atomic_store_n(&g_on, g_thread != NULL, __ATOMIC_RELEASE);
}

void vk_target_ahead_stop(void) {
    if (!g_thread) return;
    __atomic_store_n(&g_on, 0, __ATOMIC_RELEASE);
    plat_mutex_lock(&g_lock);
    g_stop = 1;
    plat_cond_broadcast(&g_work);
    plat_mutex_unlock(&g_lock);
    plat_thread_join(g_thread);
    g_thread = NULL;
    for (int i = 0; i < SLOTS; i++) {
        if (g_t[i].state == READY) release(&g_t[i]);
        g_t[i].state = FREE;
    }
    g_c.held = 0;
    if (g_c.noted)
        rt_log("vk targets ahead: %llu large depth targets described, %llu made ahead, %llu taken (%llu waited for), "
               "%llu begun too late, %llu given back unused, %llu refused; at most %.1f MiB held",
               (unsigned long long)g_c.noted, (unsigned long long)g_c.made, (unsigned long long)g_c.taken,
               (unsigned long long)g_c.waits, (unsigned long long)g_c.late, (unsigned long long)g_c.expired,
               (unsigned long long)g_c.refused, g_c.peak / 1048576.0);
}

void vk_target_ahead_counts(VkTargetAhead *out) {
    plat_mutex_lock(&g_lock);
    *out = g_c;
    plat_mutex_unlock(&g_lock);
}

void vk_target_ahead_test(int hold, uint64_t cap, uint32_t age) {
    plat_mutex_lock(&g_lock);
    g_hold = hold, g_test_cap = cap, g_test_age = age;
    plat_cond_broadcast(&g_work);
    plat_mutex_unlock(&g_lock);
}

int vk_target_ahead_idle(uint64_t timeout_ns) {
    uint64_t end = plat_now_ns() + timeout_ns;
    for (;;) {
        int busy = 0;
        plat_mutex_lock(&g_lock);
        for (int i = 0; i < SLOTS; i++) busy |= g_t[i].state == WAITING || g_t[i].state == MAKING;
        plat_mutex_unlock(&g_lock);
        if (!busy || plat_now_ns() > end) return !busy;
        plat_sleep_ns(1000000);
    }
}
