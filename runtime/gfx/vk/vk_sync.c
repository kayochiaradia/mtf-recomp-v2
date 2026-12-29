// The frame pipeline's threads: guest threads queue jobs, the replay thread records and submits them in order, the
// completion thread waits for the GPU and finishes them. doc: docs/dev/reference/vk-backend.md#threads
//
// Every job gets the next value of one timeline semaphore when it is queued: the value the front end's fences and
// syncs wait for (nothing is recorded on the guest thread). The replay thread turns jobs into command buffers and
// signals the value after its last buffer. The completion thread waits in order, carries out what the
// CPU must see after the GPU's work (timestamps, event writes: VkPost), hands the job's command buffer, descriptor
// pools and upload arena back and publishes the value as completed. Lock order: g_lock (this file) before the queue
// lock (g_qlock, also taken by the present thread); neither is held while calling into the front end.
#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cpu_account.h"
#include "base/frame_parts.h"
#include "base/mem_account.h"
#include "nvn/nvn_ids.h"
#include "nvn/nvn_pace.h"
#include "vk_hold.h"
#include "vk_latency.h"
#include "vk_pass_stats.h"
#include "vk_record.h"
#include "vk_retire.h"

typedef struct {
    VkCommandBuffer cb;
    VkCommandBuffer pre;            // mirror copies submitted before cb, made on demand
    VkQueryPool qp;
    int refresh;                    // pre is recorded: the mirrors this part reads are brought up to date there
} Part;

// Submissions of one job, the last included.
enum { PARTS = 8 };

typedef struct Slot {
    Part part[PARTS];               // same arenas, lifetime and completion value for all of them
    int parts;                      // those begun: the last one signals the job's value
    VkDescriptorPool *dp;
    uint32_t ndp, dp_cap;
    VkArena arena, banks;           // staging (host memory); banks (device-local host-visible first)
    struct Slot *next;
} Slot;

static PlatMutex g_lock;
// Each queue has one consumer. Fence and function waits have multiple callers with different targets.
// doc: docs/dev/reference/vk-backend.md#threads
static PlatCond g_queued, g_submitted_jobs, g_fence_done, g_call_done;
static unsigned g_fence_waiters;   // under g_lock, includes timed waits until they reacquire it
static VkJob *g_head, *g_tail;      // queued for the replay thread
static VkJob *g_chead, *g_ctail;    // submitted, waiting for the GPU
static uint64_t g_seq, g_completed;
static uint64_t g_released;         // --vk-frame-overlap: the last job the game need not wait for (g_completed when off)
static int g_overlap;
static PlatMutex g_release;         // letting jobs go, in order: replay and completion threads; taken before g_lock
static uint64_t g_ahead;            // jobs let go before the GPU ran them
static uint64_t g_held[VK_HOLD_KINDS];   // jobs held, by reason
static uint64_t g_submitted;        // the last job the replay thread submitted (written by it, read in its calls)
static int g_stop, g_replay_done;
static PlatThread *g_replay, *g_completion;
static VkSemaphore g_timeline;
static VkCommandPool g_pool;        // the replay thread's
static VkCommandPool g_record_pool; // the parts' buffers: the recorder thread records them while g_pool's are in use
static VkCommandBuffer g_one_shot;  // the replay thread's calls' (vk_sync_one_shot_begin), from g_pool
static Slot *g_free;                // finished slots for the replay thread to reuse (g_lock)
PlatMutex g_qlock;                  // the VkQueue (submits and presents)
uint64_t g_vk_frames;
enum { RECORDED = 64 };
static uint64_t g_recorded_at[RECORDED];   // under g_lock: when the last jobs were submitted, by number
static uint64_t g_record_ns, g_jobs, g_wait_ns;
static uint64_t g_guest_waits, g_guest_wait_ns, g_guest_wait_max, g_calls, g_call_ns;   // the game's threads

// The back end's own threads by OS id: a call that would wait for one of them (the end of a run after a fatal error on
// that thread) must not be made from it.
// replay, completion, present, pool import, the texture prefetch helpers (vk_tex_prefetch.c, up to 7), recorder, and room
enum { OWN_MAX = 16 };
static struct { uint32_t id; const char *name; } g_own[OWN_MAX];

void vk_sync_thread_mark(const char *name) {
    for (int i = 0; i < OWN_MAX; i++)
        if (!__atomic_load_n(&g_own[i].id, __ATOMIC_ACQUIRE)) {
            g_own[i].name = name;
            __atomic_store_n(&g_own[i].id, plat_thread_id(), __ATOMIC_RELEASE);
            return;
        }
}

const char *vk_sync_own_thread(void) {
    uint32_t me = plat_thread_id();
    for (int i = 0; i < OWN_MAX; i++)
        if (__atomic_load_n(&g_own[i].id, __ATOMIC_ACQUIRE) == me) return g_own[i].name;
    return NULL;
}

void vk_job_post(VkJob *j, uint32_t kind, uint64_t gpu, uint32_t size, uint64_t value) {
    if (j->npost == j->post_cap) {
        j->post_cap = j->post_cap ? j->post_cap * 2 : 16;
        j->post = realloc(j->post, j->post_cap * sizeof *j->post);
    }
    j->post[j->npost++] = (VkPost){gpu, kind, size, value};
}

static void write_reports(VkJob *j);

uint64_t vk_sync_fence(void) { return __atomic_load_n(&g_seq, __ATOMIC_ACQUIRE); }
uint64_t vk_sync_completed(void) { return __atomic_load_n(&g_completed, __ATOMIC_ACQUIRE); }

// Under g_lock. A nonempty queue cannot have a sleeping consumer that still needs a signal.
static void queue_locked(VkJob *j) {
    if (g_tail) g_tail->next = j;
    else {
        g_head = j;
        plat_cond_signal(&g_queued);
    }
    g_tail = j;
}

void vk_sync_enqueue(VkJob *j) {
    plat_mutex_lock(&g_lock);
    j->seq = g_seq + 1;
    __atomic_store_n(&g_seq, j->seq, __ATOMIC_RELEASE);
    j->t_queued = plat_now_ns();
    if (FRAME_CONTEXT_ON()) {
        if (j->kind == VKJ_PRESENT) {
            j->link = j->present.link;
            frame_link_event((FrameLinkEvent){.event = "queue-picture", .link = j->link, .ns = j->t_queued,
                .job = j->seq, .window_frame = j->present.frame});
        } else j->link = frame_link_queue(j->seq, j->t_queued);
    }
    queue_locked(j);
    plat_mutex_unlock(&g_lock);
}

uint64_t vk_sync_released(void) { return __atomic_load_n(&g_released, __ATOMIC_ACQUIRE); }

static void publish_released(uint64_t to) {
    plat_mutex_lock(&g_lock);
    if (to > g_completed) g_ahead++;
    __atomic_store_n(&g_released, to, __ATOMIC_RELEASE);
    if (g_fence_waiters) plat_cond_broadcast(&g_fence_done);
    plat_mutex_unlock(&g_lock);
}

// The next job in order the game may be told is done although the GPU has not run it. None past a picture still with
// the GPU: the game stays at most one picture ahead, so the queue does not grow. NULL: none now.
static VkJob *next_ahead(void) {
    plat_mutex_lock(&g_lock);
    VkJob *j = g_chead;
    for (; j && j->seq <= g_released; j = j->next)
        if (j->kind == VKJ_PRESENT) {
            j = NULL;
            break;
        }
    plat_mutex_unlock(&g_lock);
    return j;
}

// Under g_release. The game waits for its fences to use memory again. A recorded job whose reads were copied and whose
// results come back through copies no longer needs that wait. doc: docs/dev/reference/vk-backend.md#frame-overlap
static void release_ahead(void) {
    if (!g_overlap) return;
    for (VkJob *j; (j = next_ahead()) != NULL && !j->hold;) {
        write_reports(j);
        publish_released(j->seq);
    }
}

static int wait_for(const uint64_t *reached, uint64_t value, uint64_t timeout_ns) {
    uint64_t t0 = plat_now_ns(), end = timeout_ns == ~0ull ? ~0ull : t0 + timeout_ns;
    plat_mutex_lock(&g_lock);
    int waited = *reached < value;
    uint64_t render = 0, gpu = 0;
    if (waited) g_fence_waiters++;
    while (*reached < value) {
        uint64_t now = plat_now_ns();
        if (now >= end) break;
        plat_cond_wait_ns(&g_fence_done, &g_lock, end - now < 100000000ull ? end - now : 100000000ull);
    }
    int ok = *reached >= value;
    if (waited) g_fence_waiters--;
    if (waited && !vk_sync_own_thread()) {   // a game thread waited for the GPU: counted for the run's report
        uint64_t d = plat_now_ns() - t0;
        g_guest_waits++, g_guest_wait_ns += d;
        if (d > g_guest_wait_max) g_guest_wait_max = d;
        // for the monitor: until the replay thread had submitted the job, then until the GPU had run it
        uint64_t at = value <= g_submitted ? g_recorded_at[value % RECORDED] : t0 + d;
        render = at > t0 ? at - t0 < d ? at - t0 : d : 0, gpu = d - render;
    }
    plat_mutex_unlock(&g_lock);
    if (render) frame_parts_wait_shared(FRAME_WAIT_RENDER, render);
    if (gpu) frame_parts_wait_shared(FRAME_WAIT_GPU, gpu);
    return ok;
}

int vk_sync_wait(uint64_t value, uint64_t timeout_ns) { return wait_for(&g_completed, value, timeout_ns); }
int vk_sync_wait_released(uint64_t value, uint64_t timeout_ns) { return wait_for(&g_released, value, timeout_ns); }

void vk_sync_drain(void) { vk_sync_wait(vk_sync_fence(), ~0ull); }

// For the frame table (vk_present.c): the replay thread's recording time and the game's waits for the GPU so far.
void vk_sync_counters(uint64_t *record_ns, uint64_t *guest_wait_ns) {
    plat_mutex_lock(&g_lock);
    *record_ns = g_record_ns, *guest_wait_ns = g_guest_wait_ns;
    plat_mutex_unlock(&g_lock);
}

// ---- the replay thread
static Slot *slot_get(void) {
    plat_mutex_lock(&g_lock);
    Slot *s = g_free;
    if (s) g_free = s->next;
    plat_mutex_unlock(&g_lock);
    if (!s) {
        s = calloc(1, sizeof *s);
        if (!s) rt_fatal("vk: out of host memory for a recording slot");
    } else {
        for (uint32_t i = 0; i < s->ndp; i++) VK_CHECK(vkResetDescriptorPool(g_vk.dev, s->dp[i], 0));
    }
    s->parts = 0;
    return s;
}

static void begin_buffer(VkCommandBuffer *cb, VkCommandPool pool) {
    if (!*cb) {
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                          VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VK_CHECK(vkAllocateCommandBuffers(g_vk.dev, &ai, cb));
    } else VK_CHECK(vkResetCommandBuffer(*cb, 0));
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                   VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkBeginCommandBuffer(*cb, &bi));
}

// doc: docs/dev/reference/vk-backend.md#early-submission
static VkCommandBuffer begin_part(Slot *s, int refresh) {
    Part *p = &s->part[s->parts++];
    if (!p->cb) p->qp = vk_gputime_pool();
    p->refresh = refresh;
    begin_buffer(&p->cb, g_record_pool);
    if (refresh) begin_buffer(&p->pre, g_pool);
    vk_gputime_mark(refresh ? p->pre : p->cb, p->qp, 0);
    return p->cb;
}

// A descriptor set for the job (pools of 256 sets; a new pool when the current one is full).
VkDescriptorSet vk_job_descriptor_set(VkJob *j, VkDescriptorSetLayout layout) {
    Slot *s = j->slot;
    for (;;) {
        if (j->dp_used < s->ndp) {
            VkDescriptorSet set;
            VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, s->dp[j->dp_used], 1,
                                              &layout};
            VkResult r = vkAllocateDescriptorSets(g_vk.dev, &ai, &set);
            if (r == VK_SUCCESS) return set;
            if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL)
                vk_die(r, "vkAllocateDescriptorSets", __FILE__, __LINE__);
            j->dp_used++;
            continue;
        }
        if (s->ndp == s->dp_cap) {
            s->dp_cap = s->dp_cap ? s->dp_cap * 2 : 4;
            s->dp = realloc(s->dp, s->dp_cap * sizeof *s->dp);
        }
        VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 256 * 16},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 256 * 8},
                                        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256 * 16},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 256 * 2}};
        VkDescriptorPoolCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 256, 4, sizes};
        VK_CHECK(vkCreateDescriptorPool(g_vk.dev, &ci, NULL, &s->dp[s->ndp]));
        s->ndp++;
    }
}

static void submit_cb(VkCommandBuffer pre, VkCommandBuffer cb, uint64_t value, FrameLink link) {   // pre: run first (may be null)
    VkCommandBufferSubmitInfo ci[2] = {{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, pre},
                                       {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, cb}};
    VkSemaphoreSubmitInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, g_timeline, value,
                                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    VkSubmitInfo2 sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, NULL, 0, 0, NULL, pre ? 2u : 1u, pre ? ci : ci + 1,
                         value ? 1u : 0u, &si};
    uint64_t request = plat_now_ns();
    plat_mutex_lock(&g_qlock);
    uint64_t locked = plat_now_ns();
    vk_latency_submit(g_vk.queue, link, &sub, VK_NULL_HANDLE);
    uint64_t submitted = plat_now_ns();
    plat_mutex_unlock(&g_qlock);
    frame_parts_replay(REPLAY_SUBMIT, submitted - request);
    if (submitted - request > NVN_PERIOD_NS)
        rt_log("vk sync: job %llu queue lock %.2f ms, submit %.2f ms", (unsigned long long)value,
               (locked - request) / 1e6, (submitted - locked) / 1e6);
}

// --vk-serial: the job is waited for at once; one the GPU fails is named with its last programs.
// doc: docs/dev/reference/vk-backend.md#a-lost-gpu
static uint64_t g_serial_waits;   // jobs waited for at once (vk-serial, which the menu can change during the run)
void vk_sync_serial_set(int on) {
    if (__atomic_exchange_n(&g_vkcfg.serial, on, __ATOMIC_RELAXED) != on)
        rt_log("vk sync: each job waited for at once %s (vk-serial); so far %llu jobs waited for", on ? "on" : "off",
               (unsigned long long)__atomic_load_n(&g_serial_waits, __ATOMIC_RELAXED));
}
static void serial_wait(const VkJob *j) {
    __atomic_add_fetch(&g_serial_waits, 1, __ATOMIC_RELAXED);
    VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &g_timeline, &j->seq};
    VkResult r = vkWaitSemaphores(g_vk.dev, &wi, 10ull * 1000000000ull);
    if (r == VK_SUCCESS) return;
    rt_log("vk: job %llu (%s) did not finish on the GPU (%s); the last programs it drew with:",
           (unsigned long long)j->seq, j->kind == VKJ_PRESENT ? "a present" : "a submission", vk_result_name(r));
    if (j->kind == VKJ_SUBMIT) vk_exec_recent_log();
    vk_die(r == VK_TIMEOUT ? VK_ERROR_DEVICE_LOST : r, "vkWaitSemaphores (--vk-serial)", __FILE__, __LINE__);
}

static uint64_t prefixes;
uint64_t vk_sync_prefixes(void) { return prefixes; }

// doc: docs/dev/reference/vk-backend.md#early-submission
static void submit_part(VkJob *j, int last) {
    Part *p = &j->slot->part[j->slot->parts - 1];
    g_hold_cmd = NVN_ID_COUNT;
    if (p->refresh) {
        vk_pool_sync_used(p->pre, j->arena);
        VK_CHECK(vkEndCommandBuffer(p->pre));
    }
    if (last) vk_gputime_trace_mark(p->cb, j->kind == VKJ_PRESENT ? "the present job's end" : "a job's end");
    vk_gputime_mark(p->cb, p->qp, 1);
    vk_record_end();
    VK_CHECK(vkEndCommandBuffer(p->cb));
    if (FRAME_LINK_ON()) {
        if (last) frame_link_parts(j->link, j->seq, p->refresh, plat_now_ns());
        else frame_link_event((FrameLinkEvent){.event = "submit-prefix", .link = j->link,
            .ns = plat_now_ns(), .job = j->seq});
    }
    submit_cb(p->refresh ? p->pre : VK_NULL_HANDLE, p->cb, last ? j->seq : 0, j->link);
}

// The parts before the last have no timeline signal. Only run_job can publish completion, after all
// of them are on the same queue. The slot, descriptors, uploads and guest posts remain one job.
// doc: docs/dev/reference/vk-backend.md#early-submission
VkCommandBuffer vk_sync_submit_prefix(VkJob *j) {
    Slot *s = j->slot;
    if (s->parts >= PARTS || !vk_pool_can_submit() || vk_trace_active() ||
        __atomic_load_n(&g_vkcfg.serial, __ATOMIC_RELAXED)) return VK_NULL_HANDLE;
    submit_part(j, 0);
    prefixes++;
    VkCommandBuffer cb = begin_part(s, vk_pool_job_begin(j->banks, j->seq));
    vk_record_begin(cb);
    return cb;
}

static void run_job(VkJob *j) {
    uint64_t t0 = plat_now_ns();
    if (FRAME_LINK_ON()) frame_link_event((FrameLinkEvent){.event = "replay-start", .link = j->link, .ns = t0, .job = j->seq});
    Slot *s = slot_get();
    s->banks.local = 1;
    j->slot = s, j->arena = &s->arena, j->banks = &s->banks, j->dp_used = 0;
    VkCommandBuffer cb = begin_part(s, j->kind == VKJ_SUBMIT && vk_pool_job_begin(j->banks, j->seq));
    if (j->kind == VKJ_SUBMIT) {
        vk_record_begin(cb);
        vk_exec_record(j, cb);
        if (j->ops_owner) gfx_stream_check(j->ops_owner, "replayed");
    } else if (j->kind == VKJ_PRESENT) {
        vk_pool_present(cb, j->arena);
        vk_present_record(&j->present, j, cb);
        if (vk_pass_stats_on) vk_pass_frame();
    }
    if (j->kind == VKJ_SUBMIT) vk_pool_job_end(s->part[s->parts - 1].cb, j), vk_pool_small_end(s->part[s->parts - 1].cb, j);
    submit_part(j, 1);
    j->hold = vk_pool_holds();
    vk_hold_job();
    if (j->kind == VKJ_PRESENT && !j->link.uncertain) latency_mark(j->link.latency, LAT_SUBMIT_END, j->link.frame);
    if (FRAME_LINK_ON()) frame_link_event((FrameLinkEvent){.event = "replay-end", .link = j->link,
        .ns = plat_now_ns(), .job = j->seq});
    __atomic_store_n(&g_submitted, j->seq, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_vkcfg.serial, __ATOMIC_RELAXED) && j->seq) serial_wait(j);
    if (j->kind == VKJ_PRESENT) vk_trace_present(&j->present);
    j->t_recorded = plat_now_ns();
    frame_parts_replay(REPLAY_WORK, j->t_recorded - t0);
    plat_mutex_lock(&g_lock);
    g_record_ns += j->t_recorded - t0, g_jobs++;
    if (j->seq) g_recorded_at[j->seq % RECORDED] = j->t_recorded;
    j->next = NULL;
    if (g_ctail) g_ctail->next = j;
    else {
        g_chead = j;
        plat_cond_signal(&g_submitted_jobs);
    }
    g_ctail = j;
    for (int i = 0; i < VK_HOLD_KINDS; i++) g_held[i] += j->hold >> i & 1;
    plat_mutex_unlock(&g_lock);
    plat_mutex_lock(&g_release);
    release_ahead();
    plat_mutex_unlock(&g_release);
}

static VkJob *replaying;   // replay thread only, for one-shot Vulkan parts issued within a job
static uint32_t one_shots;

static void replay_main(void *arg) {
    (void)arg;
    vk_sync_thread_mark("vk-replay");
    VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
                                  VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g_vk.qfam};
    VK_CHECK(vkCreateCommandPool(g_vk.dev, &ci, NULL, &g_pool));
    VK_CHECK(vkCreateCommandPool(g_vk.dev, &ci, NULL, &g_record_pool));
    plat_mutex_lock(&g_lock);
    for (;;) {
        static CaSite site;
        if (!site) site = ca_site("vk-replay: the job queue");
        while (!g_head && !g_stop) {
            plat_cond_wait(&g_queued, &g_lock);
            ca_wake(site, g_head != NULL);
        }
        if (!g_head) break;
        VkJob *j = g_head;
        g_head = j->next;
        if (!g_head) g_tail = NULL;
        plat_mutex_unlock(&g_lock);
        replaying = j, one_shots = 0;
        static uint64_t last_render;
        if (j->link.frame > last_render && !j->link.uncertain &&
            latency_mark(j->link.latency, LAT_SUBMIT_START, j->link.frame)) last_render = j->link.frame;
        if (j->kind == VKJ_CALL) {   // a function the caller waits for (texels, one-shot work), or a posted one
            int posted = j->fn_posted;
            if (FRAME_LINK_ON()) frame_link_event((FrameLinkEvent){.event = "replay-start", .link = j->link,
                .ns = plat_now_ns(), .job = j->trace_job});
            j->fn(j->fn_ctx);
            if (FRAME_LINK_ON()) {
                frame_link_event((FrameLinkEvent){.event = "replay-end", .link = j->link,
                    .ns = plat_now_ns(), .job = j->trace_job});
            }
            replaying = NULL;
            if (posted) free(j);     // nobody waits for it (vk_sync_post)
            plat_mutex_lock(&g_lock);
            if (!posted) {
                j->fn_done = 1;
                plat_cond_broadcast(&g_call_done);
            }
            continue;
        }
        run_job(j);
        replaying = NULL;
        plat_mutex_lock(&g_lock);
    }
    // An empty input queue alone does not prove that the last job has been submitted.
    g_replay_done = 1;
    plat_cond_signal(&g_submitted_jobs);
    plat_mutex_unlock(&g_lock);
}

void vk_sync_on_replay(void (*fn)(void *), void *ctx) {
    VkJob j = {.kind = VKJ_CALL, .fn = fn, .fn_ctx = ctx};
    plat_mutex_lock(&g_lock);
    if (FRAME_CONTEXT_ON()) j.trace_job = frame_link_queue_call(&j.link, 0, plat_now_ns());
    queue_locked(&j);
    uint64_t t0 = plat_now_ns();
    while (!j.fn_done) plat_cond_wait(&g_call_done, &g_lock);
    g_calls++, g_call_ns += plat_now_ns() - t0;
    plat_mutex_unlock(&g_lock);
}

// doc: docs/dev/reference/vk-memory.md#textures-given-back
// A function for the replay thread in stream order that nobody waits for: it runs once every job queued before it
// was submitted and before any job queued after it is recorded (the images of a finalized pool: vk_tex_gc.c).
void vk_sync_post(void (*fn)(void *), void *ctx) {
    VkJob *j = calloc(1, sizeof *j);
    if (!j) rt_fatal("vk: out of host memory");
    j->kind = VKJ_CALL, j->fn = fn, j->fn_ctx = ctx, j->fn_posted = 1;
    plat_mutex_lock(&g_lock);
    if (FRAME_LINK_ON()) j->trace_job = frame_link_queue_call(&j->link, 1, plat_now_ns());
    queue_locked(j);
    plat_mutex_unlock(&g_lock);
}

uint64_t vk_sync_submitted(void) { return __atomic_load_n(&g_submitted, __ATOMIC_ACQUIRE); }

// One-shot work on the replay thread: its own command buffer, submitted at once, waited for.
VkCommandBuffer vk_sync_one_shot_begin(void) {
    VkCommandBuffer cb = g_one_shot;
    if (!cb) {   // from this back end's pool (a back end made again must not reuse the last one's)
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_pool,
                                          VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VK_CHECK(vkAllocateCommandBuffers(g_vk.dev, &ai, &cb));
        g_one_shot = cb;
    }
    VK_CHECK(vkResetCommandBuffer(cb, 0));
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                   VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkBeginCommandBuffer(cb, &bi));
    return cb;
}

void vk_sync_one_shot_end(VkCommandBuffer cb) {
    VK_CHECK(vkEndCommandBuffer(cb));
    VkFence f;
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK_CHECK(vkCreateFence(g_vk.dev, &fi, NULL, &f));
    VkCommandBufferSubmitInfo ci = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, cb};
    VkSubmitInfo2 sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, NULL, 0, 0, NULL, 1, &ci, 0, NULL};
    plat_mutex_lock(&g_qlock);
    if (FRAME_LINK_ON() && replaying)
        frame_link_event((FrameLinkEvent){.event = "one-shot", .link = replaying->link, .ns = plat_now_ns(),
            .job = replaying->trace_job ? replaying->trace_job : replaying->seq, .part = ++one_shots});
    vk_latency_submit(g_vk.queue, replaying ? replaying->link : (FrameLink){0}, &sub, f);
    plat_mutex_unlock(&g_qlock);
    VK_CHECK(vkWaitForFences(g_vk.dev, 1, &f, VK_TRUE, ~0ull));
    vkDestroyFence(g_vk.dev, f, NULL);
}

// ---- the completion thread
static void write_reports(VkJob *j) {   // under g_release, once: when the job is let go, or done
    if (j->posted) return;
    j->posted = 1;
    for (uint32_t i = 0; i < j->npost; i++) {
        const VkPost *p = &j->post[i];
        if (p->kind == VKP_COPYBACK || p->kind == VKP_RESULT) continue;
        uint64_t avail;
        uint8_t *m = gfx_gpu_to_host(p->gpu, &avail);
        if (!m || avail < p->size) {
            rt_log("vk: a report or event at GPU %#llx is in no memory pool: not written", (unsigned long long)p->gpu);
            continue;
        }
        if (p->kind == VKP_TIMESTAMP) {   // NVNcounterData {counter, timestamp}: 0 and the front end's clock
            uint64_t d[2] = {p->value, gfx_now_ns()};
            memcpy(m, d, 16);
        } else if (p->kind == VKP_ADD32) {
            __atomic_fetch_add((uint32_t *)(void *)m, (uint32_t)p->value, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n((uint32_t *)(void *)m, (uint32_t)p->value, __ATOMIC_RELEASE);
        }
    }
}

static void finish_posts(VkJob *j) {   // what the GPU wrote first: the data before any report of it
    for (uint32_t i = 0; i < j->npost; i++) {
        const VkPost *p = &j->post[i];
        uint8_t *to = (uint8_t *)(uintptr_t)p->gpu;
        const uint8_t *from = (const uint8_t *)(uintptr_t)p->value;
        if (p->kind == VKP_COPYBACK) memcpy(to, from, p->size);
        else if (p->kind == VKP_RESULT) vk_pool_small_back(to, from, p->size, j->seq);
    }
    plat_mutex_lock(&g_release);
    write_reports(j);
    plat_mutex_unlock(&g_release);
}

static void completion_main(void *arg) {
    (void)arg;
    vk_sync_thread_mark("vk-complete");
    plat_mutex_lock(&g_lock);
    for (;;) {
        static CaSite site;
        if (!site) site = ca_site("vk-complete: the submitted jobs");
        while (!g_chead && !g_replay_done) {
            plat_cond_wait(&g_submitted_jobs, &g_lock);
            ca_wake(site, g_chead != NULL);
        }
        if (!g_chead) break;
        VkJob *j = g_chead;
        plat_mutex_unlock(&g_lock);
        uint64_t t0 = plat_now_ns();
        VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &g_timeline, &j->seq};
        VkResult r;
        while ((r = vkWaitSemaphores(g_vk.dev, &wi, 1000000000ull)) == VK_TIMEOUT)
            rt_log("vk: the GPU has not finished job %llu after %.0f s", (unsigned long long)j->seq,
                   (plat_now_ns() - t0) / 1e9);
        if (r != VK_SUCCESS) vk_die(r, "vkWaitSemaphores", __FILE__, __LINE__);
        uint64_t signalled = plat_now_ns();
        g_wait_ns += signalled - t0;
        finish_posts(j);
        if (j->passes) vk_pass_done(j);
        VkQueryPool qp[PARTS];
        for (int i = 0; i < j->slot->parts; i++) qp[i] = j->slot->part[i].qp;
        vk_gputime_done(qp, j->slot->parts, j);
        uint64_t done = plat_now_ns();
        vk_arena_reset(&j->slot->arena, done), vk_arena_reset(&j->slot->banks, done);
        vk_pool_gc(j->seq);
        vk_tex_gc(j->seq);
        vk_retire_collect(j->seq);
        plat_mutex_lock(&g_release);
        plat_mutex_lock(&g_lock);
        g_chead = j->next;
        if (!g_chead) g_ctail = NULL;
        j->slot->next = g_free, g_free = j->slot;
        uint64_t ready = plat_now_ns();
        __atomic_store_n(&g_completed, j->seq, __ATOMIC_RELEASE);
        if (g_released < j->seq) __atomic_store_n(&g_released, j->seq, __ATOMIC_RELEASE);
        if (g_fence_waiters) plat_cond_broadcast(&g_fence_done);
        plat_mutex_unlock(&g_lock);
        release_ahead();
        plat_mutex_unlock(&g_release);
        // Never nest the image lock under the job lock. The reserved image stays busy until this handoff.
        if (j->picture) vk_present_ready(j->picture, ready);
        if (ready - t0 > NVN_PERIOD_NS)
            rt_log("vk sync: job %llu timeline wait %.2f ms, completion work %.2f ms",
                   (unsigned long long)j->seq, (signalled - t0) / 1e6, (ready - signalled) / 1e6);
        if (j->kind == VKJ_SUBMIT) ma_add(vk_job_records_row(), -(int64_t)j->bytes);
        if (j->ops_owner) gfx_stream_drop(j->ops_owner);
        else free((void *)j->ops);
        free(j->post), free(j);
        plat_mutex_lock(&g_lock);
    }
    plat_mutex_unlock(&g_lock);
}

int vk_sync_start(void) {
    prefixes = 0;
    // A back end made again in the same process (the self-tests make several) starts from nothing: the last one's
    // stop flag would end the new threads at once and every wait for them would hang.
    g_stop = g_replay_done = 0, g_head = g_tail = g_chead = g_ctail = NULL;
    g_seq = g_completed = g_submitted = g_released = 0, g_vk_frames = 0;
    g_overlap = cfg_bool("vk-frame-overlap"), g_ahead = 0;
    memset(g_held, 0, sizeof g_held);
    g_record_ns = g_jobs = g_wait_ns = g_guest_waits = g_guest_wait_ns = g_guest_wait_max = g_calls = g_call_ns = 0;
    vk_retire_restart();
    VkSemaphoreTypeCreateInfo ti = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo ci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &ti};
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &ci, NULL, &g_timeline));
    vk_hold_start(), vk_pass_start();
    if (!vk_record_start()) return 0;
    g_replay = plat_thread_start(replay_main, NULL, 4 << 20, "vk-replay");
    g_completion = plat_thread_start(completion_main, NULL, 1 << 20, "vk-complete");
    return g_replay && g_completion;
}

void vk_sync_stop(void) {
    vk_sync_drain();
    plat_mutex_lock(&g_lock);
    g_stop = 1;
    plat_cond_signal(&g_queued);
    if (!g_replay) {   // partial startup
        g_replay_done = 1;
        plat_cond_signal(&g_submitted_jobs);
    }
    plat_mutex_unlock(&g_lock);
    if (g_replay) plat_thread_join(g_replay);
    if (g_completion) plat_thread_join(g_completion);
    g_replay = g_completion = NULL;
    vk_record_stop();
    memset(g_own, 0, sizeof g_own);
    vkDeviceWaitIdle(g_vk.dev);
    vk_retire_collect(UINT64_MAX);   // the GPU is idle: what was let go goes, and what is let go from now goes at once
    vk_retire_report();
    while (g_free) {
        Slot *s = g_free;
        g_free = s->next;
        for (uint32_t i = 0; i < s->ndp; i++) vkDestroyDescriptorPool(g_vk.dev, s->dp[i], NULL);
        for (int i = 0; i < PARTS; i++)
            if (s->part[i].qp) vk_gputime_destroy(s->part[i].qp);
        vk_arena_free(&s->arena), vk_arena_free(&s->banks);
        free(s->dp), free(s);
    }
    if (prefixes) rt_log("vk sync: %llu parts of jobs went to the GPU before their recording ended", (unsigned long long)prefixes);
    vk_gputime_log();
    vk_gputime_destroy(VK_NULL_HANDLE);
    if (g_pool) vkDestroyCommandPool(g_vk.dev, g_pool, NULL);
    if (g_record_pool) vkDestroyCommandPool(g_vk.dev, g_record_pool, NULL);
    if (g_timeline) vkDestroySemaphore(g_vk.dev, g_timeline, NULL);
    g_pool = g_record_pool = VK_NULL_HANDLE, g_timeline = VK_NULL_HANDLE, g_one_shot = VK_NULL_HANDLE;
    rt_log("vk sync: %llu jobs, recording %.1f ms in all (%.3f ms a job), completion thread waited %.1f ms, %llu jobs "
           "waited for at once (vk-serial)", (unsigned long long)g_jobs, g_record_ns / 1e6,
           g_jobs ? g_record_ns / 1e6 / (double)g_jobs : 0.0, g_wait_ns / 1e6, (unsigned long long)g_serial_waits);
    rt_log("vk sync: frame overlap %s: %llu jobs let go before the GPU ran them; held by a read in place %llu, a write "
           "%llu, a first fill %llu, the pool mode %llu", g_overlap ? "on" : "off", (unsigned long long)g_ahead,
           (unsigned long long)g_held[0], (unsigned long long)g_held[1], (unsigned long long)g_held[2],
           (unsigned long long)g_held[3]);
    vk_hold_log(), vk_pass_log();
    rt_log("vk sync: the game's threads waited for the GPU %llu times, %.1f ms in all (longest %.1f ms); %llu calls "
           "on the replay thread (texel reads and writes) took %.1f ms", (unsigned long long)g_guest_waits,
           g_guest_wait_ns / 1e6, g_guest_wait_max / 1e6, (unsigned long long)g_calls, g_call_ns / 1e6);
}
