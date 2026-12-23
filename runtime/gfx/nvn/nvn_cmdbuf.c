// NVNcommandBuffer: command and control memory, recording, command handles. doc: docs/dev/reference/frame-pipeline.md#command-buffers
//
// What the console does: commands are GPU methods written into the command memory the game adds; control memory
// holds what a handle needs; when either runs out the driver calls the game's memory callback, which adds more.
// EndRecording returns a handle to the commands, valid until the game reuses that memory.
// What we do: the commands are recorded in host memory (nvn_cmd.h), never in the game's; the game's memory is
// accounted as if they were written there (each record's size counts as command bytes, 16 control bytes per handle
// and per called handle), so the memory callback comes when the console's would, give or take the record sizes.
// A handle is the host address of the recording; it lives until the game adds the control memory its 16 bytes were
// counted in again (the console's own lifetime), and an unknown handle is fatal, naming when it was retired.
// Ported in idea from mkw-recomp runtime/gfx/nvn/api/nvn_api_cmd.c @ 6de36c19 (MIT): host recordings, handle = host
// copy retired by control memory reuse, called handles inlined. The record format and the accounting are new.
#include "nvn_cmdbuf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvn_ids.h"
#include "nvn_stream.h"

FAMILY_DEFINE(nvn_fam_cmdbuf, "command buffer", 0x44434e4eu, NVN_CMDBUF_TAG_OFF, NvnCmdBuf);

#define CTL_PER_HANDLE 16   // control bytes a handle or a called handle takes

// ---- recordings and handles
static PlatMutex g_rec_lock;
static NvnRec **g_recs;   // open addressing on the handle value
static uint64_t g_rec_cap, g_rec_live;

// The last retired handles, for the message when one is called again: which control memory was added over it.
#define RETIRED 1024
static struct { uint64_t handle; const uint8_t *ctl, *base; uint64_t size, ns; } g_retired[RETIRED];
static uint64_t g_retired_n;

// The live recordings also by the 4 KiB page of their control bytes, so that control memory added again retires the
// recordings inside it without looking at the others. Walking every slot of the handle table instead, under the
// lock, on each nvnCommandBufferAddControlMemory, made the game's six command-recording workers queue behind each
// other at the match's intro cuts (the sampling profiler, 2026-12-08: up to half of their busy samples in that walk,
// most of the rest waiting for the lock in EndRecording). doc: docs/dev/reference/frame-pipeline.md#command-buffers
#define PAGE_BUCKETS (1u << 16)
static NvnRec *g_by_page[PAGE_BUCKETS];   // chains through NvnRec.page_next; g_rec_lock held

static uint32_t page_bucket(uint64_t page) { return (uint32_t)((page * 0x9E3779B97F4A7C15ull) >> 48); }

static uint64_t rec_hash(uint64_t h) { return (h >> 4) * 0x9E3779B97F4A7C15ull; }

static void rec_insert(NvnRec *r) {   // g_rec_lock held
    if ((g_rec_live + 1) * 2 > g_rec_cap) {
        uint64_t cap = g_rec_cap ? g_rec_cap * 2 : 1024;
        NvnRec **t = calloc(cap, sizeof *t);
        if (!t) rt_fatal("nvn: out of host memory for command handles");
        for (uint64_t i = 0; i < g_rec_cap; i++)
            if (g_recs[i] && g_recs[i] != (NvnRec *)1) {
                uint64_t j = rec_hash((uintptr_t)g_recs[i]) & (cap - 1);
                while (t[j]) j = (j + 1) & (cap - 1);
                t[j] = g_recs[i];
            }
        free(g_recs);
        g_recs = t, g_rec_cap = cap;
    }
    uint64_t j = rec_hash((uintptr_t)r) & (g_rec_cap - 1);
    while (g_recs[j] && g_recs[j] != (NvnRec *)1) j = (j + 1) & (g_rec_cap - 1);
    g_recs[j] = r, g_rec_live++;
    uint32_t b = page_bucket((uintptr_t)r->ctl >> 12);
    r->page_next = g_by_page[b], g_by_page[b] = r;
}

static uint64_t rec_slot(uint64_t handle) {   // g_rec_lock held; g_rec_cap when absent
    if (!g_rec_cap || !handle) return g_rec_cap;
    for (uint64_t j = rec_hash(handle) & (g_rec_cap - 1), n = 0; g_recs[j] && n < g_rec_cap; j = (j + 1) & (g_rec_cap - 1), n++)
        if ((uintptr_t)g_recs[j] == handle) return j;
    return g_rec_cap;
}

static NvnRec *rec_find(uint64_t handle, const char *proc, int hold) {
    plat_mutex_lock(&g_rec_lock);
    uint64_t j = rec_slot(handle);
    NvnRec *r = j < g_rec_cap ? g_recs[j] : NULL;
    if (r && hold) nvn_rec_hold(r);
    char was[200] = "never a handle, or retired before the last 1024";
    if (!r)
        for (uint64_t k = g_retired_n; k-- > (g_retired_n > RETIRED ? g_retired_n - RETIRED : 0);)
            if (g_retired[k % RETIRED].handle == handle) {
                snprintf(was, sizeof was, "retired %.3f s ago: its control bytes at %p, control memory %p+%#llx added "
                         "again", (plat_now_ns() - g_retired[k % RETIRED].ns) / 1e9, (const void *)g_retired[k % RETIRED].ctl,
                         (const void *)g_retired[k % RETIRED].base, (unsigned long long)g_retired[k % RETIRED].size);
                break;
            }
    plat_mutex_unlock(&g_rec_lock);
    if (!r) nvn_fail(proc, "command handle %#llx is not a live recording (%s)", (unsigned long long)handle, was);
    return r;
}
const NvnRec *nvn_rec_of(uint64_t handle, const char *proc) { return rec_find(handle, proc, 0); }
NvnRec *nvn_rec_take(uint64_t handle, const char *proc) { return rec_find(handle, proc, 1); }

int nvn_rec_is_live(uint64_t handle) {
    plat_mutex_lock(&g_rec_lock);
    int live = rec_slot(handle) < g_rec_cap;
    plat_mutex_unlock(&g_rec_lock);
    return live;
}

// The recordings of one page bucket whose control bytes lie in [ctl, ctl + size) die; g_rec_lock held.
static void retire_bucket(uint32_t b, const uint8_t *ctl, uint64_t size) {
    for (NvnRec **pp = &g_by_page[b]; *pp;) {
        NvnRec *r = *pp;
        if (r->ctl < ctl || r->ctl >= ctl + size) {
            pp = &r->page_next;
            continue;
        }
        *pp = r->page_next;
        uint64_t j = rec_slot((uint64_t)(uintptr_t)r);
        if (j < g_rec_cap) g_recs[j] = (NvnRec *)1, g_rec_live--;   // a tombstone keeps the probe chains
        uint64_t k = g_retired_n++ % RETIRED;
        g_retired[k].handle = (uint64_t)(uintptr_t)r, g_retired[k].ctl = r->ctl, g_retired[k].base = ctl;
        g_retired[k].size = size, g_retired[k].ns = plat_now_ns();
        nvn_rec_drop(r);   // its bytes stay while a submission still reads them
    }
}

// The console reuses the memory of a handle when the game adds its control memory again: the handle dies.
static void retire_recordings(const uint8_t *ctl, uint64_t size) {
    if (!size) return;
    uint64_t first = (uintptr_t)ctl >> 12, last = ((uintptr_t)ctl + size - 1) >> 12;
    plat_mutex_lock(&g_rec_lock);
    if (last - first + 1 >= PAGE_BUCKETS) {   // more pages than buckets: each bucket once
        for (uint32_t b = 0; b < PAGE_BUCKETS; b++) retire_bucket(b, ctl, size);
    } else {
        for (uint64_t p = first; p <= last; p++) retire_bucket(page_bucket(p), ctl, size);
    }
    plat_mutex_unlock(&g_rec_lock);
}

uint64_t nvn_rec_live(void) { return g_rec_live; }

// ---- the object
NvnCmdBuf *nvn_cmdbuf_of(const void *guest, const char *proc) { return nvn_obj_get(&nvn_fam_cmdbuf, guest, proc); }

// The driver's fields that the game's inlined SDK code reads: no room at the cursor, so an inlined command write
// always takes the procedure call (+0 cursor, +8 end); +0x11 recording, +0x70 device, +0x78/+0x80 the callback.
static void publish(NvnCmdBuf *cb) {
    uint8_t *g = cb->h.guest;
    uint64_t cur = ~0ull, end = 0;
    memcpy(g + 0x00, &cur, 8), memcpy(g + 0x08, &end, 8);
    g[0x11] = (uint8_t)cb->recording;
    memcpy(g + 0x70, &cb->device, 8), memcpy(g + 0x78, &cb->callback, 8), memcpy(g + 0x80, &cb->callback_data, 8);
}

// NVNboolean nvnCommandBufferInitialize(NVNcommandBuffer *cmd, NVNdevice *device)
NVN_HOST(nvnCommandBufferInitialize) {
    uint8_t *g = arg_p(c, 0);
    nvn_device_of(arg_p(c, 1), "nvnCommandBufferInitialize");
    memset(g, 0, 0xB0);   // the driver's object: its Initialize clears 0xb0 bytes
    NvnCmdBuf *cb = nvn_obj_new(&nvn_fam_cmdbuf, g);
    cb->device = arg_x(c, 1);
    cb->cmd_cb_on = cb->ctl_cb_on = 1;
    publish(cb);
    ret_x(c, 1);
}

NVN_HOST(nvnCommandBufferFinalize) {
    NvnCmdBuf *cb = nvn_cmdbuf_of(arg_p(c, 0), "nvnCommandBufferFinalize");
    nvn_block_give(cb->rec, cb->rec_cap);
    nvn_obj_free(&nvn_fam_cmdbuf, arg_p(c, 0), "nvnCommandBufferFinalize");
}

NVN_HOST(nvnCommandBufferSetDebugLabel) { nvn_label(&nvn_cmdbuf_of(arg_p(c, 0), "SetDebugLabel")->h, arg_p(c, 1)); }

#define CB(proc) NvnCmdBuf *cb = nvn_cmdbuf_of(arg_p(c, 0), proc)
NVN_HOST(nvnCommandBufferSetMemoryCallback) { CB("nvnCommandBufferSetMemoryCallback"); cb->callback = arg_x(c, 1); publish(cb); }
NVN_HOST(nvnCommandBufferGetMemoryCallback) { CB("nvnCommandBufferGetMemoryCallback"); ret_x(c, cb->callback); }
NVN_HOST(nvnCommandBufferSetMemoryCallbackData) { CB("nvnCommandBufferSetMemoryCallbackData"); cb->callback_data = arg_x(c, 1); publish(cb); }
NVN_HOST(nvnCommandBufferGetMemoryCallbackData) { CB("nvnCommandBufferGetMemoryCallbackData"); ret_x(c, cb->callback_data); }
NVN_HOST(nvnCommandBufferSetCommandMemoryCallbackEnabled) { CB("SetCommandMemoryCallbackEnabled"); cb->cmd_cb_on = nvn_arg_bool(c, 1); }
NVN_HOST(nvnCommandBufferSetControlMemoryCallbackEnabled) { CB("SetControlMemoryCallbackEnabled"); cb->ctl_cb_on = nvn_arg_bool(c, 1); }
NVN_HOST(nvnCommandBufferIsRecording) { CB("nvnCommandBufferIsRecording"); ret_x(c, (uint64_t)cb->recording); }
NVN_HOST(nvnCommandBufferGetCommandMemorySize) { CB("GetCommandMemorySize"); ret_x(c, cb->cmd_size); }
NVN_HOST(nvnCommandBufferGetCommandMemoryUsed) { CB("GetCommandMemoryUsed"); ret_x(c, cb->cmd_used); }
NVN_HOST(nvnCommandBufferGetCommandMemoryFree) { CB("GetCommandMemoryFree"); ret_x(c, cb->cmd_size - cb->cmd_used); }
NVN_HOST(nvnCommandBufferGetControlMemorySize) { CB("GetControlMemorySize"); ret_x(c, cb->ctl_size); }
NVN_HOST(nvnCommandBufferGetControlMemoryUsed) { CB("GetControlMemoryUsed"); ret_x(c, cb->ctl_used); }
NVN_HOST(nvnCommandBufferGetControlMemoryFree) { CB("GetControlMemoryFree"); ret_x(c, cb->ctl_size - cb->ctl_used); }
NVN_HOST(nvnCommandBufferGetCopyRowStride) { CB("GetCopyRowStride"); ret_x(c, (uint64_t)cb->copy_row_stride); }
NVN_HOST(nvnCommandBufferGetCopyImageStride) { CB("GetCopyImageStride"); ret_x(c, (uint64_t)cb->copy_image_stride); }
// The driver stores the mode (+0x18) and reads it in its debug-marker procedures only.
NVN_HOST(nvnCommandBufferSetRecordingMode) { CB("SetRecordingMode"); cb->mode = nvn_arg_i32(c, 1); }

// void nvnCommandBufferAddCommandMemory(NVNcommandBuffer *cmd, const NVNmemoryPool *pool, ptrdiff_t offset, size_t size)
NVN_HOST(nvnCommandBufferAddCommandMemory) {
    CB("nvnCommandBufferAddCommandMemory");
    NvnPool *p = nvn_pool_of(arg_p(c, 1), "nvnCommandBufferAddCommandMemory");
    uint64_t off = arg_x(c, 2), size = arg_x(c, 3);
    if (off > p->size || size > p->size - off) nvn_fail("nvnCommandBufferAddCommandMemory", "range past its pool");
    cb->cmd_size = size, cb->cmd_used = 0, cb->cmd_chunks++;
}

// void nvnCommandBufferAddControlMemory(NVNcommandBuffer *cmd, void *memory, size_t size)
NVN_HOST(nvnCommandBufferAddControlMemory) {
    CB("nvnCommandBufferAddControlMemory");
    uint8_t *m = arg_p(c, 1);
    uint64_t size = arg_x(c, 2);
    if (!m && size) nvn_fail("nvnCommandBufferAddControlMemory", "NULL memory of %llu bytes", (unsigned long long)size);
    retire_recordings(m, size);
    cb->ctl = m, cb->ctl_size = size, cb->ctl_used = 0;
}

// The game's memory callback, as the driver calls it: (cmd, event, minimum size, data).
static void out_of_memory(Cpu *c, NvnCmdBuf *cb, int event, uint64_t need) {
    int on = event == NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY ? cb->cmd_cb_on : cb->ctl_cb_on;
    if (!cb->callback || !on || cb->in_callback) {
        nvn_note("nvnCommandBuffer", "out of %s memory with no callback to call: recording on",
                 event ? "control" : "command");
        return;
    }
    cb->in_callback = 1;
    rt_call(c, cb->callback, 4, (uint64_t)(uintptr_t)cb->h.guest, (uint64_t)event, need, cb->callback_data);
    cb->in_callback = 0;
}

// Command memory is asked for only when the buffer has none: the records live in host memory, so a full chunk needs no
// other. The console asks at each full chunk, and every answer takes the lock of the game's allocator (six recording
// workers queued on it at a court's entry). The rule is
// mkw-recomp's (runtime/gfx/nvn/api/nvn_api_cmd.c, MIT, THIRD_PARTY_NOTICES.md). Control memory keeps the console's
// rule: a handle lives until its 16 bytes there are added again.
// doc: docs/dev/reference/threads.md#asking-for-command-memory-only-once
void nvn_cmdbuf_account(Cpu *c, NvnCmdBuf *cb, uint64_t cmd_bytes, uint64_t ctl_bytes) {
    if (cmd_bytes && !cb->cmd_size)
        out_of_memory(c, cb, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY, cmd_bytes);
    if (ctl_bytes && cb->ctl_used + ctl_bytes > cb->ctl_size)
        out_of_memory(c, cb, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_CONTROL_MEMORY, ctl_bytes);
    cb->cmd_used += cmd_bytes, cb->ctl_used += ctl_bytes;
    if (cb->cmd_used > cb->cmd_size) cb->cmd_used = cb->cmd_size;   // a full chunk stays full: Used and Free hold
    if (cb->ctl_used > cb->ctl_size) cb->ctl_used = cb->ctl_size;   // the callback added nothing: counting stops
}

NVN_HOST(nvnCommandBufferBeginRecording) {
    CB("nvnCommandBufferBeginRecording");
    if (cb->recording) nvn_fail("nvnCommandBufferBeginRecording", "already recording");
    cb->recording = 1, cb->rec_len = 0, cb->rec_count = 0, cb->rec_pending = 0, cb->calls = cb->called = 0;
    publish(cb);
}

// The records leave the command buffer: a large recording takes the block they were written into and the buffer takes
// another at its next record, the others are copied out (one that left most of its block empty: a smaller one is next).
// doc: docs/dev/reference/frame-pipeline.md#the-copies-of-a-recording
static NvnRec *finish_records(NvnCmdBuf *cb) {
    if (nvn_share_mode() && nvn_block_fits(cb->rec_len, cb->rec_cap)) {
        nvn_stream_ended(0, cb->rec_len, cb->calls, cb->called);
        NvnRec *r = nvn_rec_make(cb->rec, cb->rec_cap, cb->rec_len, cb->rec_count);
        cb->rec_want = cb->rec_cap, cb->rec = NULL, cb->rec_cap = 0;
        return r;
    }
    nvn_stream_ended(cb->rec_len, 0, cb->calls, cb->called);
    uint8_t *ops = NULL;
    if (cb->rec_len && !(ops = malloc(cb->rec_len))) rt_fatal("nvn: out of host memory for a recording");
    if (cb->rec_len) memcpy(ops, cb->rec, cb->rec_len);
    uint64_t tight = nvn_share_mode() ? nvn_block_tight(cb->rec_len, cb->rec_cap) : 0;
    if (tight) nvn_block_give(cb->rec, cb->rec_cap), cb->rec = NULL, cb->rec_cap = 0, cb->rec_want = tight;
    return nvn_rec_make(ops, 0, cb->rec_len, cb->rec_count);
}

// NVNcommandHandle nvnCommandBufferEndRecording(NVNcommandBuffer *cmd)
NVN_HOST(nvnCommandBufferEndRecording) {
    CB("nvnCommandBufferEndRecording");
    if (!cb->recording) nvn_fail("nvnCommandBufferEndRecording", "not recording");
    nvn_cmdbuf_account(c, cb, 0, CTL_PER_HANDLE);
    NvnRec *r = finish_records(cb);
    // the handle's 16 control bytes are the last counted: they start 16 bytes before the cursor (the cursor itself is
    // the next chunk's first byte when they fill the chunk, and that chunk added again must not retire this handle)
    r->serial = nvn_serial_next(), r->pending = cb->rec_pending;
    r->ctl = cb->ctl + (cb->ctl_used >= CTL_PER_HANDLE ? cb->ctl_used - CTL_PER_HANDLE : 0);
    plat_mutex_lock(&g_rec_lock);
    rec_insert(r);
    plat_mutex_unlock(&g_rec_lock);
    cb->recording = 0, cb->rec_len = 0, cb->rec_count = 0;
    publish(cb);
    ret_x(c, (uint64_t)(uintptr_t)r);
}

// ---- appending records
static uint64_t *room(NvnCmdBuf *cb, uint64_t words) {   // not zeroed
    uint64_t need = cb->rec_len + words * 8;
    if (need > cb->rec_cap) {
        uint64_t cap = cb->rec_cap ? cb->rec_cap : cb->rec_want ? cb->rec_want : NVN_BLOCK_MIN;
        while (cap < need) cap *= 2;
        uint8_t *p = cb->rec ? realloc(cb->rec, cap) : nvn_block_take(cap);
        if (!p) rt_fatal("nvn: out of host memory for a recording of %llu bytes", (unsigned long long)need);
        cb->rec = p, cb->rec_cap = cap;
    }
    uint64_t *w = (uint64_t *)(cb->rec + cb->rec_len);
    cb->rec_len = need;
    return w;
}

uint64_t *nvn_cmdbuf_grow(NvnCmdBuf *cb, uint64_t words) { return memset(room(cb, words), 0, words * 8); }

// void nvnCommandBuffer{Call,Copy}Commands(NVNcommandBuffer *cmd, int count, const NVNcommandHandle *handles): the
// handles' records go into this recording; the console jumps to them (Call) or copies them (Copy), and either way
// they run in place, in order.
static void inline_handles(Cpu *c, int copy) {
    const char *proc = copy ? "nvnCommandBufferCopyCommands" : "nvnCommandBufferCallCommands";
    CB(proc);
    int n = nvn_arg_i32(c, 1);
    const uint64_t *h = arg_p(c, 2);
    if (!cb->recording) nvn_fail(proc, "not recording");
    if (n < 0 || (n && !h)) nvn_fail(proc, "%d handles at %p", n, (const void *)h);
    for (int i = 0; i < n; i++) {
        const NvnRec *r = nvn_rec_of(h[i], proc);
        nvn_cmdbuf_account(c, cb, copy ? r->bytes : 0, CTL_PER_HANDLE);
        if (!r->bytes) continue;
        memcpy(room(cb, r->bytes / 8), r->ops, r->bytes);
        cb->calls++, cb->called += r->bytes;
        cb->rec_count += r->count;
        cb->rec_pending |= r->pending;
    }
}
NVN_HOST(nvnCommandBufferCallCommands) { inline_handles(c, 0); }
NVN_HOST(nvnCommandBufferCopyCommands) { inline_handles(c, 1); }
