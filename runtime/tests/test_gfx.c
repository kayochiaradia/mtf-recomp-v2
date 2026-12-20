// Self-tests of the NVN2 front end on the null back end, the capture file it writes, and the SDK overrides of the
// graphics boundary (nv::, nn::vi). No game: the front end's host procedures are called the way lifted code calls them.
// doc: docs/dev/reference/nvn-objects.md#how-to-test-it
#include <stdio.h>
#include <string.h>

#include "backend/gfx_backends.h"
#include "base/cfg.h"
#include "base/log.h"
#include "base/sha256.h"
#include "dispatch.h"
#include "loader/override.h"
#include "nvn/gfx_backend.h"
#include "nvn/nvn.h"
#include "nvn/nvn_api.h"
#include "nvn/nvn_cmdbuf.h"
#include "nvn/nvn_front.h"
#include "nvn/nvn_work.h"
#include "override/overrides.h"
#include "platform/platform.h"
#include "replay/replay.h"
#include "selftest.h"

#define H(name) void nvn_h_##name(Cpu *c);
H(nvnDeviceInitialize) H(nvnMemoryPoolInitialize) H(nvnMemoryPoolFinalize) H(nvnMemoryPoolMap)
H(nvnMemoryPoolGetBufferAddress) H(nvnMemoryPoolGetFlags) H(nvnMemoryPoolGetSize) H(nvnMemoryPoolMapVirtual)
H(nvnCommandBufferInitialize) H(nvnCommandBufferAddCommandMemory) H(nvnCommandBufferAddControlMemory)
H(nvnCommandBufferBeginRecording) H(nvnCommandBufferEndRecording) H(nvnCommandBufferReportValue)
H(nvnCommandBufferCallCommands) H(nvnCommandBufferCopyCommands) H(nvnCommandBufferFenceSync)
H(nvnCommandBufferPushGraphicsConstantsDeferred)
H(nvnCommandBufferCopyBufferToBuffer) H(nvnQueueInitialize) H(nvnQueueSubmitCommands) H(nvnQueueFinish)
H(nvnSyncInitialize) H(nvnQueueFenceSync) H(nvnSyncWait) H(nvnTextureBuilderGetStorageSize) H(nvnTextureInitialize)
H(nvnWindowInitialize) H(nvnWindowAcquireTexture) H(nvnQueuePresentTexture) H(nvnWindowSetPresentInterval)
H(nvnProgramInitialize) H(nvnProgramSetShaders)
#undef H

static uint64_t call(Cpu *c, GuestFn fn, const uint64_t *a, int n) {
    for (int i = 0; i < n; i++) c->x[i] = a[i];
    fn(c);
    return c->x[0];
}
#define ARGS(...) (uint64_t[]){__VA_ARGS__}, (int)(sizeof((uint64_t[]){__VA_ARGS__}) / 8)
#define CALL(c, name, ...) call((c), nvn_h_##name, ARGS(__VA_ARGS__))
#define P(x) ((uint64_t)(uintptr_t)(x))

static struct {
    uint8_t *dev, *queue, *sync;
    uint8_t *a, *b;            // pool objects: CPU-visible, and CPU_NO_ACCESS
    uint8_t *amem, *bmem;
    uint64_t agpu, bgpu;
    char capture[1100];
} g;

static uint8_t *pool(Cpu *c, uint32_t flags, uint8_t *mem, uint64_t size) {
    uint8_t *o = (uint8_t *)(uintptr_t)st_alloc(0x100), b[0x40] = {0};
    memcpy(b + 4, &flags, 4);
    uint64_t m = P(mem);
    memcpy(b + 0x10, &m, 8), memcpy(b + 0x18, &size, 8);
    CHECK_EQ(CALL(c, nvnMemoryPoolInitialize, P(o), P(b)), 1);
    return o;
}

// Device and pools; the back end is the null one inside a capture of 2 frames, which gfx-capture reads back.
static void t_pools(Cpu *c) {
    char dir[1000];
    CHECK(st_folder("gfx", dir, sizeof dir));
    CHECK(plat_mkdir_p(dir));
    snprintf(g.capture, sizeof g.capture, "%s/t.nvncap", dir);
    gfx_backend_set(gfx_capture_wrap(&gfx_null_backend, g.capture, 2));
    g.dev = (uint8_t *)(uintptr_t)st_alloc(0x2000);
    uint8_t db[0x40] = {0};
    CHECK_EQ(CALL(c, nvnDeviceInitialize, P(g.dev), P(db)), 1);
    uint32_t vis = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    uint32_t hidden = NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    g.amem = (uint8_t *)(uintptr_t)st_alloc(0x40000), g.bmem = (uint8_t *)(uintptr_t)st_alloc(0x10000);
    g.a = pool(c, vis, g.amem, 0x40000), g.b = pool(c, hidden, g.bmem, 0x10000);
    g.agpu = CALL(c, nvnMemoryPoolGetBufferAddress, P(g.a)), g.bgpu = CALL(c, nvnMemoryPoolGetBufferAddress, P(g.b));
    CHECK_EQ(g.agpu, P(g.amem));                                        // the guest address is the GPU address
    CHECK_EQ(CALL(c, nvnMemoryPoolMap, P(g.a)), P(g.amem));
    CHECK_EQ(CALL(c, nvnMemoryPoolGetFlags, P(g.a)), vis);
    CHECK_EQ(CALL(c, nvnMemoryPoolGetSize, P(g.a)), 0x40000);
    CHECK(g.bgpu >= NVN_GPU_WINDOW_BASE && g.bgpu < NVN_GPU_WINDOW_BASE + NVN_GPU_WINDOW_SIZE);
    CHECK_EQ(CALL(c, nvnMemoryPoolMap, P(g.b)), 0);                     // no CPU access: no mapping
    uint64_t avail = 0;
    CHECK_EQ(P(nvn_gpu_to_host(g.bgpu + 0x10, &avail)), P(g.bmem + 0x10));
    CHECK_EQ(avail, 0x10000 - 0x10);
    uint64_t reused = nvn_gpu_reuses();
    CHECK_EQ(P(nvn_gpu_to_host(g.bgpu, &avail)), P(g.bmem));
    CHECK_EQ(avail, 0x10000);
    CHECK_EQ(P(nvn_gpu_to_host(g.bgpu + 0x11, NULL)), P(g.bmem + 0x11));
    CHECK_EQ(nvn_gpu_reuses() - reused, 2);
    CHECK_EQ(P(nvn_gpu_to_host(g.agpu + 0x40000, NULL)), 0);            // one past the end
    // memory the host wrote outside NVN (a decoded picture): to the back end inside a pool (the capture records it),
    // counted only outside
    uint64_t hw_in0, hw_out0, hw_in1, hw_out1;
    nvn_host_writes(&hw_in0, &hw_out0);
    nvn_host_wrote(g.agpu + 0x3000, 0x1000);
    nvn_host_wrote(P(st_alloc(0x1000)), 0x1000);
    nvn_host_writes(&hw_in1, &hw_out1);
    CHECK_EQ(hw_in1 - hw_in0, 1);
    CHECK_EQ(hw_out1 - hw_out0, 1);
    // sparse: a physical pool's second page mapped into a virtual pool's third
    uint8_t *pmem = (uint8_t *)(uintptr_t)st_alloc(0x20000);
    uint8_t *phys = pool(c, NVN_MEMORY_POOL_FLAGS_PHYSICAL | hidden, pmem, 0x20000);
    uint8_t *virt = pool(c, NVN_MEMORY_POOL_FLAGS_VIRTUAL | hidden, NULL, 0x40000);
    uint64_t vgpu = CALL(c, nvnMemoryPoolGetBufferAddress, P(virt));
    CHECK_EQ(nvn_gpu_virtual_bytes(g.bgpu), 0);
    CHECK_EQ(nvn_gpu_virtual_bytes(vgpu), 0x40000);
    CHECK_EQ(nvn_gpu_virtual_bytes(vgpu + 0x3ffff), 1);
    CHECK_EQ(P(nvn_gpu_to_host(vgpu + 0x20000, NULL)), 0);              // unmapped
    uint64_t *rq = (uint64_t *)(uintptr_t)st_alloc(0x1000);
    uint64_t map[5] = {P(phys), 0x10000, 0x20000, 0x10000, 0};
    memcpy(rq, map, sizeof map);
    CHECK_EQ(CALL(c, nvnMemoryPoolMapVirtual, P(virt), 1, P(rq)), 1);
    CHECK_EQ(P(nvn_gpu_to_host(vgpu + 0x20008, &avail)), P(pmem + 0x10008));
    CHECK_EQ(nvn_gpu_virtual_bytes(vgpu + 0x20008), 0x20000 - 8);
    CHECK_EQ(avail, 0x10000 - 8);                                       // to the end of the 64 KiB page
    uint32_t v = 0xABCD1234;
    nvn_gpu_write(vgpu + 0x20010, &v, 4, "test");
    CHECK_EQ(*(uint32_t *)(void *)(pmem + 0x10010), 0xABCD1234);
    uint64_t bad[5] = {P(phys), 0x10000, 0x21000, 0x10000, 0};          // not 64 KiB aligned: refused, nothing changes
    memcpy(rq, bad, sizeof bad);
    CHECK_EQ(CALL(c, nvnMemoryPoolMapVirtual, P(virt), 1, P(rq)), 0);
    CHECK_EQ(P(nvn_gpu_to_host(vgpu + 0x20000, NULL)), P(pmem + 0x10000));
    reused = nvn_gpu_reuses();
    CHECK_EQ(P(nvn_gpu_to_host(vgpu + 0x20010, &avail)), P(pmem + 0x10010));
    CHECK_EQ(nvn_gpu_reuses() - reused, 1);
    CHECK_EQ(avail, 0xfff0);
    CHECK_EQ(P(nvn_gpu_to_host(vgpu + 0x30000, &avail)), 0);
    CHECK_EQ(avail, 0);
    map[1] = 0;    // same virtual address, a new physical page
    memcpy(rq, map, sizeof map);
    CHECK_EQ(CALL(c, nvnMemoryPoolMapVirtual, P(virt), 1, P(rq)), 1);
    CHECK_EQ(P(nvn_gpu_to_host(vgpu + 0x20010, &avail)), P(pmem + 0x10));
    CHECK_EQ(avail, 0xfff0);
    CHECK_EQ(P(nvn_gpu_to_host(vgpu + 0x20000, NULL)), P(pmem));
    uint64_t unmap[5] = {0, 0, 0x20000, 0x10000, 0};
    memcpy(rq, unmap, sizeof unmap);
    CHECK_EQ(CALL(c, nvnMemoryPoolMapVirtual, P(virt), 1, P(rq)), 1);
    CHECK_EQ(P(nvn_gpu_to_host(vgpu + 0x20000, NULL)), 0);
    CALL(c, nvnMemoryPoolFinalize, P(virt));
    CALL(c, nvnMemoryPoolFinalize, P(phys));
    CHECK_EQ(nvn_gpu_pool(vgpu), 0);
}

// doc: docs/dev/reference/frame-pipeline.md#queues
static uint64_t submitted[128], submission_id;
static uint32_t submitted_count;
static void inspect_submit(const GfxSubmit *s) {
    CHECK(s->s.bytes <= sizeof submitted);
    memset(submitted, 0xee, sizeof submitted);
    if (s->s.bytes && s->s.bytes <= sizeof submitted) memcpy(submitted, s->s.ops, s->s.bytes);
    submitted_count = s->s.count;
    submission_id++;
}
static uint64_t inspected_id(void) { return submission_id; }

static void submit_blocks(Cpu *c, uint8_t *cmd, uint64_t *hs) {
    const GfxBackend *saved = gfx_backend();
    static const GfxBackend inspect = {.submit = inspect_submit, .fence = inspected_id};
    uint8_t *sync = (uint8_t *)(uintptr_t)st_alloc(0x100);
    CHECK_EQ(CALL(c, nvnSyncInitialize, P(sync), P(g.dev)), 1);
    NvnSync *fence = nvn_sync_of(sync, "test");
    const NvnRec *plain = nvn_rec_of(hs[0], "test");
    uint8_t bytes[11] = {0};
    // The source changes *after* CallCommands and CopyCommands and again before the second submit.
    CALL(c, nvnCommandBufferBeginRecording, P(cmd));
    CALL(c, nvnCommandBufferPushGraphicsConstantsDeferred, P(cmd), 0, 0, sizeof bytes, P(bytes));
    CALL(c, nvnCommandBufferFenceSync, P(cmd), P(sync), NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
    hs[1] = CALL(c, nvnCommandBufferEndRecording, P(cmd));
    CALL(c, nvnCommandBufferBeginRecording, P(cmd));
    CALL(c, nvnCommandBufferCallCommands, P(cmd), 2, P(hs));
    hs[1] = CALL(c, nvnCommandBufferEndRecording, P(cmd));
    CALL(c, nvnCommandBufferBeginRecording, P(cmd));
    CALL(c, nvnCommandBufferCopyCommands, P(cmd), 1, P(hs + 1));
    hs[1] = CALL(c, nvnCommandBufferEndRecording, P(cmd));
    hs[2] = hs[0];
    gfx_backend_set(&inspect);
    for (int i = 1; i <= 2; i++) {
        memset(bytes, i * 23, sizeof bytes);
        CALL(c, nvnQueueSubmitCommands, P(g.queue), 3, P(hs));
        CHECK_EQ(submitted_count, 8);
        CHECK(fence->fenced && fence->fence == submission_id);
        const NvnOp *op = (const NvnOp *)submitted;
        for (int n = 0; n < 8; n++) {
            if ((const uint8_t *)op >= (const uint8_t *)(submitted + 128)) { CHECK(0); break; }
            CHECK_EQ(op->flags, NVN_OP_RESOLVED);
            if (n == 4) {
                NvnArg args[4];
                CHECK_EQ(nvn_cmd_decode(op, args, 4), 4);
                CHECK_EQ(op->words, 6);
                const uint8_t *data = (const uint8_t *)(NVN_OP_WORDS(op) + 3);
                CHECK(!memcmp(data, bytes, sizeof bytes));
                for (int j = 11; j < 16; j++) CHECK_EQ(data[j], 0);
            }
            op = NVN_OP_NEXT(op);
        }
    }
    uint64_t last = fence->fence;
    CALL(c, nvnQueueSubmitCommands, P(g.queue), 1, P(hs));
    CHECK_EQ(submitted_count, plain->count);
    CHECK_EQ(fence->fence, last);
    CHECK_EQ(((NvnOp *)submitted)->flags, NVN_OP_RESOLVED);
    // A new recording on the same buffer must forget both bits from the nested deferred block.
    CALL(c, nvnCommandBufferBeginRecording, P(cmd));
    CALL(c, nvnCommandBufferReportValue, P(cmd), 7, g.agpu + 0x100);
    hs[2] = CALL(c, nvnCommandBufferEndRecording, P(cmd));
    CHECK_EQ(nvn_rec_of(hs[2], "test")->pending, 0);
    CALL(c, nvnQueueSubmitCommands, P(g.queue), 1, P(hs + 2));
    CHECK_EQ(submitted_count, 1);
    CHECK_EQ(fence->fence, last);
    CALL(c, nvnQueueSubmitCommands, P(g.queue), 0, 0);
    CHECK_EQ(submitted_count, 0);
    gfx_backend_set(saved);
}

// A recorded command buffer submitted to a queue: the null back end carries out what the CPU can see.
static void t_submit(Cpu *c) {
    uint8_t *cmd = (uint8_t *)(uintptr_t)st_alloc(0x100), *ctl = (uint8_t *)(uintptr_t)st_alloc(0x1000);
    CHECK_EQ(CALL(c, nvnCommandBufferInitialize, P(cmd), P(g.dev)), 1);
    CALL(c, nvnCommandBufferAddCommandMemory, P(cmd), P(g.a), 0, 0x1000);
    CALL(c, nvnCommandBufferAddControlMemory, P(cmd), P(ctl), 0x1000);
    for (int i = 0; i < 16; i++) g.amem[0x200 + i] = (uint8_t)(0x40 + i);
    CALL(c, nvnCommandBufferBeginRecording, P(cmd));
    CALL(c, nvnCommandBufferReportValue, P(cmd), 0x1234, g.agpu + 0x100);
    CALL(c, nvnCommandBufferCopyBufferToBuffer, P(cmd), g.agpu + 0x200, g.bgpu + 0x300, 16, 0);
    uint64_t handle = CALL(c, nvnCommandBufferEndRecording, P(cmd));
    CHECK(handle != 0);
    CHECK_EQ(*(uint32_t *)(void *)(g.amem + 0x100), 0);                 // nothing runs before the submit
    g.queue = (uint8_t *)(uintptr_t)st_alloc(0x2000);
    uint8_t qb[0x80] = {0};
    uint64_t dev = P(g.dev);
    memcpy(qb + 8, &dev, 8);
    CHECK_EQ(CALL(c, nvnQueueInitialize, P(g.queue), P(qb)), 1);
    uint64_t *hs = (uint64_t *)(uintptr_t)st_alloc(0x1000);
    hs[0] = handle;
    CALL(c, nvnQueueSubmitCommands, P(g.queue), 1, P(hs));
    CHECK_EQ(*(uint32_t *)(void *)(g.amem + 0x100), 0x1234);
    CHECK(!memcmp(g.bmem + 0x300, g.amem + 0x200, 16));                 // a GPU write into a CPU_NO_ACCESS pool
    g.sync = (uint8_t *)(uintptr_t)st_alloc(0x100);
    CHECK_EQ(CALL(c, nvnSyncInitialize, P(g.sync), P(g.dev)), 1);
    CHECK_EQ(CALL(c, nvnSyncWait, P(g.sync), 0), NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);   // never fenced
    CALL(c, nvnQueueFenceSync, P(g.queue), P(g.sync), NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
    CHECK_EQ(CALL(c, nvnSyncWait, P(g.sync), 1000000), NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);
    CALL(c, nvnQueueFinish, P(g.queue));
    submit_blocks(c, cmd, hs);
    // Handle lifetime: a handle lives until the control memory its 16 bytes were counted in is added again. Two
    // adjacent chunks of 32 bytes; the second handle fills the first chunk exactly: adding the second chunk (the next
    // 32 bytes) keeps it, adding the first again retires both.
    uint8_t *cmd2 = (uint8_t *)(uintptr_t)st_alloc(0x100), *blk = (uint8_t *)(uintptr_t)st_alloc(0x40);
    CHECK_EQ(CALL(c, nvnCommandBufferInitialize, P(cmd2), P(g.dev)), 1);
    CALL(c, nvnCommandBufferAddCommandMemory, P(cmd2), P(g.a), 0, 0x1000);
    CALL(c, nvnCommandBufferAddControlMemory, P(cmd2), P(blk), 0x20);
    CALL(c, nvnCommandBufferBeginRecording, P(cmd2));
    uint64_t h1 = CALL(c, nvnCommandBufferEndRecording, P(cmd2));
    CALL(c, nvnCommandBufferBeginRecording, P(cmd2));
    uint64_t h2 = CALL(c, nvnCommandBufferEndRecording, P(cmd2));
    CALL(c, nvnCommandBufferAddControlMemory, P(cmd2), P(blk + 0x20), 0x20);
    CHECK(nvn_rec_is_live(h1) && nvn_rec_is_live(h2));
    CALL(c, nvnCommandBufferAddControlMemory, P(cmd2), P(blk), 0x20);
    CHECK(!nvn_rec_is_live(h1) && !nvn_rec_is_live(h2));
}

// A program of one fragment shader: the shader is kept once by its bytes, whichever program or place names it, and
// its code is cut where the game's padding starts. A shader with its own constants (bank 1) past the padding keeps
// them beside its code, outside its key; constants declared past the code area are not kept.
static const GfxShader *one_stage(Cpu *c, const uint8_t *ctl, uint64_t code_gpu) {
    uint64_t *sd = (uint64_t *)(uintptr_t)st_alloc(0x10);
    uint8_t *prog = (uint8_t *)(uintptr_t)st_alloc(0x100);
    sd[0] = code_gpu, sd[1] = P(ctl);
    CHECK_EQ(CALL(c, nvnProgramInitialize, P(prog), P(g.dev)), 1);
    CHECK_EQ(CALL(c, nvnProgramSetShaders, P(prog), 1, P(sd)), 1);
    return nvn_shader(nvn_shader_count());
}

static void own_constants(Cpu *c, const uint8_t *ctl) {
    uint8_t *ctl2 = (uint8_t *)(uintptr_t)st_alloc(0x100), *ctl3 = (uint8_t *)(uintptr_t)st_alloc(0x100);
    uint32_t n = 0x20, at = 0xc0, past = 0xf0;   // the area is 0x100 bytes: 0xf0 + 0x20 runs past it
    memcpy(ctl2, ctl, 0x100), memcpy(ctl2 + 0x3c, &n, 4), memcpy(ctl2 + 0x40, &at, 4);
    memcpy(ctl3, ctl2, 0x100), memcpy(ctl3 + 0x40, &past, 4);
    for (int i = 0; i < 0x40; i++) g.amem[0x31000 + i] = (uint8_t)(0x80 + i);   // code, zeros, then the constants
    for (int i = 0; i < 0x20; i++) g.amem[0x310c0 + i] = (uint8_t)(0x40 + i);
    const GfxShader *s2 = one_stage(c, ctl2, g.agpu + 0x31000);
    CHECK(s2 != NULL);
    if (s2) {
        uint8_t bytes[0xd8 + 0x40], key[32];
        memcpy(bytes, ctl2, 0xd8), memcpy(bytes + 0xd8, g.amem + 0x31000, 0x40);
        sha256(bytes, sizeof bytes, key);
        CHECK_EQ(s2->code_size, 0x40);
        CHECK(!memcmp(s2->key, key, 32));   // the key: control section and trimmed code, the constants left out
        CHECK_EQ(s2->c1_size, 0x20);
        CHECK(s2->c1 && !memcmp(s2->c1, g.amem + 0x310c0, 0x20));
    }
    const GfxShader *s3 = one_stage(c, ctl3, g.agpu + 0x31000);
    CHECK(s3 && s3 != s2 && !s3->c1 && !s3->c1_size);
}

static void t_programs(Cpu *c) {
    uint8_t *ctl = (uint8_t *)(uintptr_t)st_alloc(0x100);
    uint32_t magic = 0x98761234u, size = 0x100;
    uint16_t stage = 1;
    memcpy(ctl, &magic, 4), memcpy(ctl + 0x44, &size, 4), memcpy(ctl + 0x56, &stage, 2);
    for (int i = 0; i < 0x40; i++) g.amem[0x30000 + i] = (uint8_t)(i + 1);   // 0x40 bytes of code, then zeros
    uint64_t *sd = (uint64_t *)(uintptr_t)st_alloc(0x1000);
    sd[0] = g.agpu + 0x30000, sd[1] = P(ctl);
    uint8_t *prog[2] = {(uint8_t *)(uintptr_t)st_alloc(0x100), (uint8_t *)(uintptr_t)st_alloc(0x100)};
    uint64_t before = nvn_shader_count();
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(CALL(c, nvnProgramInitialize, P(prog[i]), P(g.dev)), 1);
        CHECK_EQ(CALL(c, nvnProgramSetShaders, P(prog[i]), 1, P(sd)), 1);
    }
    CHECK_EQ(nvn_shader_count(), before + 1);   // two programs, one shader
    const GfxShader *sh = nvn_shader(before + 1);
    CHECK(sh != NULL);
    if (!sh) return;
    CHECK_EQ(sh->stage, 1);
    CHECK_EQ(sh->code_size, 0x40);
    CHECK_EQ(sh->control_size, 0xd8);
    CHECK(!memcmp(sh->code, g.amem + 0x30000, 0x40));
    CHECK(!sh->c1 && !sh->c1_size);
    own_constants(c, ctl);
}

static uint64_t g_hook_frames, g_hook_when[4];
static void hook(uint64_t frames, uint64_t when) {
    if (frames <= 4) g_hook_when[frames - 1] = when;
    g_hook_frames = frames;
}

// A window of two textures: acquire hands them out in turn, a present puts one on screen and gives the other back;
// at interval 1 a second present right after the first is shown one 60 Hz period later.
static void t_window(Cpu *c) {
    uint8_t tb[0x80] = {0};
    int32_t tw[] = {0, NVN_TEXTURE_TARGET_2D, 64, 32, 1, 1, NVN_FORMAT_RGBA8_SRGB, 0};
    memcpy(tb + 0x20, tw, sizeof tw);
    uint64_t pool_ptr = P(g.a), size = CALL(c, nvnTextureBuilderGetStorageSize, P(tb));
    CHECK(size >= 64 * 32 * 4 && size <= 0x10000);
    memcpy(tb + 0x10, &pool_ptr, 8);
    uint8_t *tex[2];
    uint64_t *list = (uint64_t *)(uintptr_t)st_alloc(0x1000);
    for (int i = 0; i < 2; i++) {
        uint64_t off = 0x10000 + (uint64_t)i * 0x10000;
        memcpy(tb + 0x18, &off, 8);
        tex[i] = (uint8_t *)(uintptr_t)st_alloc(0x100);
        CHECK_EQ(CALL(c, nvnTextureInitialize, P(tex[i]), P(tb)), 1);
        list[i] = P(tex[i]);
    }
    uint8_t wb[0x80] = {0};
    int32_t n = 2, interval_minus_1 = -1;   // interval 0: presents are shown at once
    uint64_t dev = P(g.dev), native = 0x1000, texs = P(list);
    memcpy(wb + 8, &dev, 8), memcpy(wb + 0x10, &n, 4), memcpy(wb + 0x18, &native, 8);
    memcpy(wb + 0x20, &interval_minus_1, 4), memcpy(wb + 0x28, &texs, 8);
    uint8_t *win = (uint8_t *)(uintptr_t)st_alloc(0x1000);
    CHECK_EQ(CALL(c, nvnWindowInitialize, P(win), P(wb)), 1);
    CHECK_EQ(*(int32_t *)(void *)(win + 0x18), 64);                     // the crop: the whole texture
    CHECK_EQ(*(int32_t *)(void *)(win + 0x1c), 32);
    int32_t *idx = (int32_t *)(uintptr_t)st_alloc(0x1000);
    nvn_set_present_hook(hook);
    uint64_t before = nvn_window_frames();
    for (int f = 0; f < 3; f++) {
        CHECK_EQ(CALL(c, nvnWindowAcquireTexture, P(win), P(g.sync), P(idx)), NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS);
        CHECK_EQ(*idx, f % 2);
        CALL(c, nvnQueuePresentTexture, P(g.queue), P(win), (uint64_t)*idx);
    }
    CHECK_EQ(nvn_window_frames() - before, 3);
    CALL(c, nvnWindowSetPresentInterval, P(win), 1);
    CHECK_EQ(*(int32_t *)(void *)(win + 0x28), 1);
    CALL(c, nvnWindowAcquireTexture, P(win), P(g.sync), P(idx));
    CALL(c, nvnQueuePresentTexture, P(g.queue), P(win), (uint64_t)*idx);   // the first present at interval 1
    nvn_set_present_hook(NULL);
    CHECK_EQ(g_hook_frames, before + 4);
    CHECK_EQ(g_hook_when[3] - g_hook_when[2], 16666667);   // one 60 Hz period after the previous present
}

// The capture of the run so far: names, objects, the submission, the memory it read and two presents, then its end;
// the shader with its own constants carries them at the end of its record (version 3).
static void t_capture(Cpu *c) {
    (void)c;
    FILE *f = fopen(g.capture, "rb");
    CHECK(f != NULL);
    if (!f) return;
    char magic[8];
    uint32_t ver[2];
    CHECK_EQ(fread(magic, 1, 8, f), 8);
    CHECK(!memcmp(magic, "NVNCAP01", 8));
    CHECK_EQ(fread(ver, 4, 2, f), 2);
    CHECK_EQ(ver[0], 3);
    int seen[16] = {0}, order_ok = 1, last = 0, with_c1 = 0;
    GfxMap maps[3] = {0};
    uint64_t end_frames = 0, copied_source = 0;
    uint32_t h[2];
    static uint8_t body[1 << 20];
    while (fread(h, 4, 2, f) == 2) {
        if (h[0] >= 16 || h[1] > sizeof body || fread(body, 1, h[1], f) != h[1]) {
            CHECK(0);
            break;
        }
        if (h[0] == 12 && seen[12] < 3) {   // R_MAP, in the order the back end saw the accepted requests
            CHECK_EQ(h[1], sizeof(GfxMap));
            if (h[1] == sizeof(GfxMap)) memcpy(&maps[seen[12]], body, sizeof(GfxMap));
        }
        seen[h[0]]++;
        if (h[0] == 9) {   // R_MEMORY {gpu, size, bytes}
            uint64_t gpu;
            memcpy(&gpu, body, 8);
            if (gpu <= g.agpu + 0x200 && g.agpu + 0x200 < gpu + 0x1000) copied_source = 1;
        }
        if (h[0] == 5 && h[1] >= 52) {   // R_SHADER {id, stage, control size, code size, key, control, code, c1}
            int32_t st[3];
            memcpy(st, body + 8, 12);
            uint32_t rest = h[1] - 52 - (uint32_t)st[1] - (uint32_t)st[2];
            if (rest == 0x20 && !memcmp(body + 52 + st[1] + st[2], g.amem + 0x310c0, 0x20)) with_c1++;
        }
        if (h[0] == 11) memcpy(&end_frames, body, 8);
        if (h[0] == 1 && last > 1) order_ok = 0;   // the names come first
        last = (int)h[0];
    }
    fclose(f);
    CHECK(seen[1] > 100);   // R_NAMES: every recorded command
    CHECK(seen[2] >= 4);    // R_POOL
    CHECK_EQ(seen[12], 3);  // map, remap, unmap. The misaligned request must leave no record.
    CHECK(maps[0].phys_serial != 0);
    CHECK_EQ(maps[0].phys_offset, 0x10000);
    CHECK_EQ(maps[1].phys_serial, maps[0].phys_serial);
    CHECK_EQ(maps[1].phys_offset, 0);
    CHECK_EQ(maps[2].phys_serial, 0);
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(maps[i].pool, maps[0].pool);
        CHECK_EQ(maps[i].gpu, maps[0].gpu);
        CHECK_EQ(maps[i].size, 0x10000);
    }
    CHECK_EQ(seen[5], 3);   // R_SHADER: once each (gfx-nvn-programs: one shared, one with constants, one without)
    CHECK_EQ(with_c1, 1);   // the constants after the code
    CHECK_EQ(seen[6], 4);   // R_PROGRAM: four programs
    CHECK_EQ(seen[7], 1);   // R_SUBMIT
    CHECK_EQ(seen[8], 2);   // R_PRESENT: the file ends after 2 frames
    CHECK_EQ(seen[11], 1);  // R_END
    CHECK_EQ(seen[13], 1);  // R_HOST_WRITE: the one inside a pool
    CHECK_EQ(seen[14], 1);  // R_DEVICE: the device's initialization
    CHECK_EQ(end_frames, 2);
    CHECK(copied_source);
    CHECK(order_ok);
}

// nv:: and nn::vi as the game calls them.
static uint64_t ov(Cpu *c, const OvrEntry *e, int n, const char *sym, const uint64_t *a, int argc) {
    for (int i = 0; i < n; i++)
        if (!strcmp(e[i].symbol, sym)) return call(c, e[i].fn, a, argc);
    CHECK(0);
    return ~0ull;
}
#define NV(sym, ...) ov(c, ov_nv_entries, ov_nv_count, sym, ARGS(__VA_ARGS__))
#define VI(sym, ...) ov(c, ov_vi_entries, ov_vi_count, sym, ARGS(__VA_ARGS__))

static void t_sdk_overrides(Cpu *c) {
    uint64_t mem = 1;
    CHECK(!ov_nv_booted(&mem, NULL));
    NV("_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", 0x1000, 0x2000, 0x3000, 0);
    NV("_ZN2nv18InitializeGraphicsEPvm", 0, 0);   // this game's call: the system's own memory
    CHECK(ov_nv_booted(&mem, NULL));
    CHECK_EQ(mem, 0);
    NV("_ZN2nv9InitCheckEv", 0);
    uint64_t *out = (uint64_t *)(uintptr_t)st_alloc(0x1000);
    VI("_ZN2nn2vi10InitializeEv", 0);
    CHECK_EQ(VI("_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", P(out)), 0);
    uint64_t display = out[0];
    CHECK(display != 0);
    uint32_t *res = (uint32_t *)(void *)(out + 8);
    *res = 99;
    const char *q = "_ZN2nn2vi31QueryDisplayBufferMaxResolutionEPNS0_19BufferMaxResolutionEPKNS0_7DisplayE";
    CHECK_EQ(VI(q, P(res), display), 0);
    CHECK_EQ(*res, 2);                                   // docked at 1440 lines, the default
    *res = 99;
    CHECK_EQ(VI(q, P(res), display + 8), 0x272);         // not the default display: refused, nothing written
    CHECK_EQ(*res, 99);
    CHECK_EQ(VI("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", P(out + 1), display), 0);
    CHECK_EQ(VI("_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", P(out + 2), out[1]), 0);
    CHECK(out[2] != 0 && out[2] != out[1]);
    VI("_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", out[1]);
    VI("_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", display);
    VI("_ZN2nn2vi8FinalizeEv", 0);
}

// How the game gets NVN: nvnBootstrapLoader's override hands out the address of every procedure by name, and
// nvnDeviceGetProcAddress the same; a call through it reaches the host function and is counted.
static void procs_setup(void) {
    sdk_overrides_register();
    nvn_front_register();         // the override and the registrar (not run here: no game, no driver survey)
    nvn_procs_register_hosts();   // the host functions of the H and T procedures
}

static void t_procs(Cpu *c) {
    const OvrEntry *boot = NULL;
    for (int i = 0; i < ovr_count(); i++)
        if (!strcmp(ovr_entry(i)->symbol, "nvnBootstrapLoader")) boot = ovr_entry(i);
    CHECK(boot != NULL);
    if (!boot) return;
    for (int i = 0; i < ov_nv_count; i++) CHECK(ovr_has(ov_nv_entries[i].symbol));
    for (int i = 0; i < ov_vi_count; i++) CHECK(ovr_has(ov_vi_entries[i].symbol));
    char *name = (char *)(uintptr_t)st_alloc(0x100);
    strcpy(name, "nvnDeviceGetProcAddress");
    uint64_t gpa = call(c, boot->fn, ARGS(P(name)));
    CHECK(gpa != 0);
    CHECK(rt_dispatch_lookup(gpa) != NULL);
    strcpy(name, "nvnQueueFinish");
    uint64_t finish = call(c, boot->fn, ARGS(P(name)));
    CHECK(finish != 0 && finish != gpa);
    CHECK_EQ(call(c, rt_dispatch_lookup(gpa), ARGS(P(g.dev), P(name))), finish);   // the device's answer is the same
    strcpy(name, "nvnQueueFinishX");
    CHECK_EQ(call(c, boot->fn, ARGS(P(name))), 0);   // not a procedure of this driver: NULL, as on the console
    int id = -1;
    for (int i = 0; i < nvn_proc_count(); i++)
        if (!strcmp(nvn_proc_name(i), "nvnQueueFinish")) id = i;
    CHECK(id >= 0 && nvn_proc_kind(id) == 'H');
    CHECK(g.queue != NULL);   // gfx-nvn-submit's queue: these tests run in order and share the objects they make
    if (!g.queue) return;
    uint64_t before = nvn_proc_calls(id);
    call(c, rt_dispatch_lookup(finish), ARGS(P(g.queue)));
    CHECK_EQ(nvn_proc_calls(id), before + 1);
    int kinds[3] = {0};
    for (int i = 0; i < nvn_proc_count(); i++) kinds[nvn_proc_kind(i) == 'D' ? 0 : nvn_proc_kind(i) == 'H' ? 1 : 2]++;
    CHECK_EQ(kinds[0] + kinds[1] + kinds[2], nvn_proc_count());
    CHECK(kinds[1] > 200 && kinds[0] > 300);
}

// The GPU window (nvn-objects.md#the-gpu-window): the range of a finalized virtual or CPU_NO_ACCESS pool is handed out
// again, first fit, joined with a free neighbour, once the back end completed the work queued before the finalize (a
// back end whose fence runs ahead of its completion holds it back); with --tex-release 0 the window only grows, as
// before 2026-12-10. A null back end with its own fence and completion: the test sets both.
static uint64_t g_fake_fence, g_fake_done;
static uint64_t fake_fence(void) { return g_fake_fence; }
static uint64_t fake_completed(void) { return g_fake_done; }

static uint64_t vpool(Cpu *c, uint8_t **o, uint64_t size) {
    uint32_t virt = NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    *o = pool(c, virt, NULL, size);
    return CALL(c, nvnMemoryPoolGetBufferAddress, P(*o));
}

static void t_gpu_window(Cpu *c) {
    const GfxBackend *before = gfx_backend_if_set();
    GfxBackend fake = gfx_null_backend;
    fake.fence = fake_fence, fake.completed = fake_completed;
    gfx_backend_set(&fake);
    int was = cfg_bool("tex-release");
    cfg_set("tex-release", "1", "self-test");
    const uint64_t M = 1ull << 20;
    uint64_t used0, high0, reused0, used, high, reused;
    nvn_window_counts(&used0, &high0, &reused0);
    g_fake_fence = g_fake_done = 10;
    uint8_t *a, *b, *x, *y, *z;
    uint64_t ga = vpool(c, &a, 64 * M);
    CALL(c, nvnMemoryPoolFinalize, P(a));
    nvn_window_counts(&used, &high, &reused);
    CHECK_EQ(used, used0);                                   // the range is free again
    uint64_t fit = vpool(c, &b, 64 * M);                     // first fit may include a free neighbour from a prior test
    CHECK(fit <= ga && ga - fit < 64 * M);
    ga = fit;
    CALL(c, nvnMemoryPoolFinalize, P(b));
    CHECK_EQ(vpool(c, &x, 32 * M), ga);                      // two halves...
    CHECK_EQ(vpool(c, &y, 32 * M), ga + 32 * M);
    CALL(c, nvnMemoryPoolFinalize, P(y));
    CALL(c, nvnMemoryPoolFinalize, P(x));                    // ...given back in the other order: joined
    CHECK_EQ(vpool(c, &z, 64 * M), ga);
    CALL(c, nvnMemoryPoolFinalize, P(z));
    g_fake_fence = 20;                                       // work queued after the last completed job
    CHECK_EQ(vpool(c, &a, 64 * M), ga);
    CALL(c, nvnMemoryPoolFinalize, P(a));                    // finalized with job 20 not done: held back
    uint64_t gb = vpool(c, &b, 64 * M);
    CHECK(gb != ga);
    g_fake_done = 20;
    CHECK_EQ(vpool(c, &x, 64 * M), ga);                      // job 20 done: free again
    CALL(c, nvnMemoryPoolFinalize, P(x));
    CALL(c, nvnMemoryPoolFinalize, P(b));
    nvn_window_counts(&used, &high, &reused);
    CHECK_EQ(used, used0);
    CHECK(high - high0 <= 128 * M);                          // one range past the first: the one held back
    CHECK_EQ(reused - reused0, 6);
    cfg_set("tex-release", "0", "self-test");                // as before: a finalized range is not used again
    uint64_t gt = vpool(c, &a, 64 * M);
    CHECK(gt >= NVN_GPU_WINDOW_BASE + high);
    CALL(c, nvnMemoryPoolFinalize, P(a));
    CHECK(vpool(c, &b, 64 * M) != gt);
    CALL(c, nvnMemoryPoolFinalize, P(b));
    nvn_window_counts(&used, &high, &reused);
    CHECK_EQ(used, used0);
    cfg_set("tex-release", was ? "1" : "0", "self-test");
    gfx_backend_set(before);
}

// doc: docs/dev/reference/replay.md#the-self-test
static void t_replay_records(Cpu *c) {
    (void)c;
    char dir[1000], path[1100], why[256];
    CHECK(st_folder("replay-records", dir, sizeof dir) && plat_mkdir_p(dir));
    snprintf(path, sizeof path, "%s/test.nvncap", dir);
    uint8_t data[160] = "NVNCAP01";
    data[8] = 3;
    ReplayStats st;
    ReplayOptions o = {0};
    // Ending between records is allowed. A partial header is not.
    CHECK(plat_file_write(path, data, 16));
    CHECK_EQ(replay_run(path, &gfx_null_backend, &o, &st, why, sizeof why), 0);
    CHECK(plat_file_write(path, data, 19));
    CHECK_EQ(replay_run(path, &gfx_null_backend, &o, &st, why, sizeof why), 1);
    // type, body bytes, offset within the body, byte value
    const uint8_t bad[][4] = {
        {1, 4, 2, 5}, {2, 31}, {3, 123}, {4, 43}, {5, 52, 12, 1}, {6, 79},
        {7, 17}, {7, 16, 8, 1}, {8, 47}, {9, 16, 8, 1}, {10, 47}, {10, 48, 4, 1},
        {11, 7}, {12, 39}, {13, 15}, {14, 11},
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        memset(data + 16, 0, sizeof data - 16);
        data[16] = bad[i][0], data[20] = bad[i][1], data[24 + bad[i][2]] = bad[i][3];
        CHECK(plat_file_write(path, data, 24 + data[20]));
        CHECK_EQ(replay_run(path, &gfx_null_backend, &o, &st, why, sizeof why), 1);
        CHECK_EQ(st.frames + st.memory_bytes + st.texels + st.submits, 0);
    }
}

const SelfTest st_gfx[] = {
    {"gfx-replay-records", NULL, t_replay_records},
    {"gfx-nvn-pools", NULL, t_pools},
    {"gfx-nvn-submit", NULL, t_submit},
    {"gfx-nvn-programs", NULL, t_programs},
    {"gfx-nvn-window", NULL, t_window},
    {"gfx-capture", NULL, t_capture},
    {"gfx-nvn-gpu-window", NULL, t_gpu_window},
    {"gfx-sdk-overrides", NULL, t_sdk_overrides},
    {"gfx-nvn-procs", procs_setup, t_procs},
    {NULL, NULL, NULL},
};
