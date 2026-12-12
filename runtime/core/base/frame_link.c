// One producer per ring. The file writer never holds a producer up, even on a slow or full disk.
// doc: docs/dev/reference/frame-pipeline.md#frame-link
#include "frame_link.h"
#include "latency.h"
#include "kernel/kernel.h"

#include <stdlib.h>
#include "base/log.h"
#include "platform/platform.h"

enum { THREADS = 128, ROWS = 2048 };
typedef struct {
    uint64_t head, tail;
    uint32_t tid;
    FrameLinkEvent row[ROWS];
} Ring;

static Ring *rings;
static FILE *file;
static uint64_t (*clock_ns)(void);
static PlatThread *writer;
static uint32_t threads;
// Stop admits no new rows. The writer drains after the last previously admitted producer publishes.
#define CLOSED (1u << 31)
static unsigned admissions;
static uint64_t lost, steps, frames, active_frame, active_step;
static _Thread_local uint32_t channel;
static _Thread_local FrameLink local;
static _Thread_local uint64_t reserved;
static _Thread_local int sampled;
static uint64_t background_jobs;
static uint64_t generation, flipped_frame;   // only the present thread
int frame_link_enabled;
int frame_link_latency;

// doc: docs/dev/reference/frame-pipeline.md#frame-link
static void publish(FrameLinkEvent e) {
    if (!channel) {
        channel = __atomic_add_fetch(&threads, 1, __ATOMIC_RELAXED);
        if (channel <= THREADS) rings[channel - 1].tid = plat_thread_id();
    }
    if (channel <= THREADS) {
        Ring *r = &rings[channel - 1];
        uint64_t h = __atomic_load_n(&r->head, __ATOMIC_RELAXED);
        if (h - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE) < ROWS) {
            r->row[h % ROWS] = e;
            __atomic_store_n(&r->head, h + 1, __ATOMIC_RELEASE);
            return;
        }
    }
    __atomic_fetch_add(&lost, 1, __ATOMIC_RELAXED);
}

void frame_link_event(FrameLinkEvent e) {
    if (!FRAME_LINK_ON()) return;
    unsigned before = __atomic_fetch_add(&admissions, 1, __ATOMIC_ACQ_REL);
    if (!(before & CLOSED)) publish(e);
    __atomic_fetch_sub(&admissions, 1, __ATOMIC_RELEASE);
}

uint64_t frame_link_buffered(void) {
    if (!channel || channel > THREADS) return 0;
    Ring *r = &rings[channel - 1];
    return __atomic_load_n(&r->head, __ATOMIC_RELAXED) - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
}

static void drain(void) {
    uint32_t n = __atomic_load_n(&threads, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < n && i < THREADS; i++) {
        Ring *r = &rings[i];
        uint64_t tail = __atomic_load_n(&r->tail, __ATOMIC_RELAXED);
        uint64_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
        while (tail != head) {
            FrameLinkEvent e = r->row[tail++ % ROWS];
            fprintf(file, "%s\t%llu\t%u\t%llu\t%llu\t%d\t%llu\t%u\t%llu\t%llu\t%u\t%u\t%llu\t%llu\t%u\t%llu\t%llu\n",
                    e.event, (unsigned long long)e.ns, r->tid, (unsigned long long)e.link.step,
                    (unsigned long long)e.link.frame, e.link.uncertain, (unsigned long long)e.job, e.part,
                    (unsigned long long)e.slot_ns, (unsigned long long)e.generation, e.pad, e.style,
                    (unsigned long long)e.sample, (unsigned long long)e.buttons, e.image,
                    (unsigned long long)e.gpu_ns, (unsigned long long)e.window_frame);
        }
        __atomic_store_n(&r->tail, tail, __ATOMIC_RELEASE);
    }
}

static void write_rows(void *arg) {
    (void)arg;
    fputs("event\tns\ttid\tstep\tframe\tuncertain\tjob\tpart\tslot_ns\tgeneration\tpad\tstyle\tsample\tbuttons\timage\tgpu_ns\twindow_frame\n", file);
    while (__atomic_load_n(&admissions, __ATOMIC_ACQUIRE) != CLOSED) {
        drain();
        plat_sleep_ns(5000000);
    }
    drain();
    fprintf(file, "end\t%llu\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t%llu\t0\t0\t0\t0\n",
            (unsigned long long)clock_ns(), (unsigned long long)__atomic_load_n(&lost, __ATOMIC_RELAXED));
    int failed = ferror(file);
    if (fclose(file) || failed) rt_say("frame-link: trace write failed; check free space in the log folder");
}

int frame_link_start(FILE *out, uint64_t (*now)(void)) {
    clock_ns = now;
    if (!out) return 0;
    file = out;
    rings = calloc(THREADS, sizeof *rings);
    if (rings) writer = plat_thread_start(write_rows, NULL, 0, "frame-link");
    if (!writer) {
        free(rings);
        fclose(file);
        return 0;
    }
    __atomic_store_n(&frame_link_enabled, 1, __ATOMIC_RELEASE);
    return 1;
}

void frame_link_finish(void) {
    if (!writer) return;
    __atomic_store_n(&frame_link_enabled, 0, __ATOMIC_RELEASE);
    __atomic_fetch_or(&admissions, CLOSED, __ATOMIC_ACQ_REL);
    plat_thread_join(writer);
    writer = NULL;
    free(rings);
    rings = NULL;
}

uint64_t frame_link_queue_call(FrameLink *link, int background, uint64_t ns) {
    // Recorder calls have no timeline signal. Keep their identifiers disjoint from timeline-valued jobs.
    uint64_t job = (1ull << 63) | __atomic_add_fetch(&background_jobs, 1, __ATOMIC_RELAXED);
    *link = background ? (FrameLink){0} : frame_link_context();
    frame_link_event((FrameLinkEvent){.event = background ? "background" : "queue-call",
        .link = *link, .ns = ns, .job = job});
    return job;
}

void frame_link_leave(void) {
    latency_mark(local.latency, LAT_SIM_END, reserved);
    local = (FrameLink){0};
    reserved = 0;
    __atomic_store_n(&active_frame, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&active_step, 0, __ATOMIC_RELEASE);
}

void frame_link_step(void) {
    uint64_t ns = FRAME_LINK_ON() ? clock_ns() : 0;   // the step's start, before any driver sleep
    latency_mark(local.latency, LAT_SIM_END, reserved);
    reserved = 0;
    sampled = 0;
    local = (FrameLink){.step = __atomic_add_fetch(&steps, 1, __ATOMIC_RELAXED)};
    __atomic_store_n(&active_frame, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&active_step, local.step, __ATOMIC_RELEASE);
    local.latency = latency_session();
    if (local.latency) {
        // Only while a driver session runs does a step own its picture id before the draw; off, ids are taken at the
        // draw exactly as the diagnostic always did.
        reserved = __atomic_add_fetch(&frames, 1, __ATOMIC_RELAXED);
        // One pacer per picture (latency.md#which-wait-paces-a-frame). A provider that sleeps (Reflex) yields to the
        // display slot for a timed picture, claimed before input or a skipped draw; it sleeps only for an untimed
        // step. A provider without a sleep (Anti-Lag) paces at its input update and the slot yields, as before.
        if (latency_provider()->sleep && latency_timed_display()) local.paced = LAT_DISPLAY_SLOT;
        else if (latency_provider()->sleep) {
            kern_core_leave();
            if (latency_sleep(local.latency, reserved)) local.paced = LAT_DRIVER_WAIT;
            kern_core_enter();
        }
        latency_mark(local.latency, LAT_SIM_START, reserved);
    }
    if (FRAME_LINK_ON()) frame_link_event((FrameLinkEvent){.event = "step", .link = local, .ns = ns});
}

void frame_link_draw(void) {
    local.frame = reserved ? reserved : __atomic_add_fetch(&frames, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&active_frame, local.frame, __ATOMIC_RELEASE);
    if (FRAME_LINK_ON()) frame_link_event((FrameLinkEvent){.event = "draw", .link = local, .ns = clock_ns()});
}

void frame_link_skip(void) {
    if (FRAME_LINK_ON()) frame_link_event((FrameLinkEvent){.event = "skip", .link = {.step = local.step}, .ns = clock_ns()});
}

FrameLink frame_link_context(void) {
    uint64_t current = __atomic_load_n(&active_frame, __ATOMIC_ACQUIRE);
    if (local.step) {
        uint64_t frame = current == local.frame ? local.frame : 0;
        return (FrameLink){local.step, frame, !frame, local.latency, local.paced, 0};
    }
    // Concurrent producers have no ownership proof. Only expose the frame candidate, never claim the step.
    return (FrameLink){.frame = current, .uncertain = 1};
}

FrameLink frame_link_queue(uint64_t job, uint64_t ns) {
    FrameLink link = frame_link_context();
    frame_link_event((FrameLinkEvent){.event = "queue", .link = link, .ns = ns, .job = job});
    return link;
}

void frame_link_parts(FrameLink link, uint64_t job, int pre, uint64_t ns) {
    FrameLinkEvent e = {.event = "submit-pre", .link = link, .ns = ns, .job = job};
    if (pre) frame_link_event(e);
    e.event = "submit", e.part = !!pre;
    frame_link_event(e);
}

void frame_link_swapchain(void) { generation++; }
uint64_t frame_link_generation(void) { return generation; }

void frame_link_flip(FrameLink link, uint64_t job, uint64_t slot, uint32_t image,
                     uint64_t window_frame, int success, uint64_t start, uint64_t end) {
    int repeat = link.frame && link.frame == flipped_frame;
    if (success) flipped_frame = link.frame;
    FrameLinkEvent e = {.link = link, .ns = start, .job = job, .slot_ns = slot, .generation = generation,
                        .image = image, .window_frame = window_frame};
    e.event = success ? (repeat ? "repeat" : "flip") : "flip-failed";
    frame_link_event(e);
    e.event = "flip-end", e.ns = end;
    frame_link_event(e);
}

FrameLink frame_link_picture(FrameLink acquired, uint64_t slot_ns) {
    // A known acquire labels this specific window texture even if another producer presents it a step later.
    FrameLink p = acquired.frame && !acquired.uncertain ? acquired : frame_link_context();
    if (!p.frame || p.uncertain) p.frame = __atomic_add_fetch(&frames, 1, __ATOMIC_RELAXED);
    if (FRAME_LINK_ON()) frame_link_event((FrameLinkEvent){.event = "picture", .link = p, .ns = clock_ns(), .slot_ns = slot_ns});
    uint64_t expected = p.frame;
    __atomic_compare_exchange_n(&active_frame, &expected, 0, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    if (local.frame == p.frame) local.frame = 0;
    return p;
}

void frame_link_input(void) {
    if (!local.latency || sampled) return;
    sampled = 1;
    int may_pace = !latency_provider()->sleep;
    if (may_pace) kern_core_leave();
    if (latency_mark(local.latency, LAT_INPUT, reserved) && may_pace && !local.paced) local.paced = LAT_DRIVER_WAIT;
    if (may_pace) kern_core_enter();
}

void frame_link_read(uint32_t pad, uint32_t style, uint64_t sample, uint64_t buttons, uint64_t ns) {
    FrameLink link = local;
    if (!link.step) {
        link.step = __atomic_load_n(&active_step, __ATOMIC_ACQUIRE);
        link.uncertain = 1;
    }
    frame_link_event((FrameLinkEvent){"read", link, ns, .pad = pad, .style = style, .sample = sample, .buttons = buttons});
}
