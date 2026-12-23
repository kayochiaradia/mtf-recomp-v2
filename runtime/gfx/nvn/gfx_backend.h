// The interface between the NVN2 front end and what executes its work: the null back end (no GPU), the capture
// decorator (writes a file, then forwards), and the Vulkan back end of a later phase. doc: docs/dev/reference/gfx-backend.md
//
// The front end owns every NVN object and calls a back end only with plain data: interned texture views and sampler
// states, shaders and programs by serial, memory pools by GPU address, and resolved command streams (nvn_cmd.h).
// One back end is active (gfx_backend_set before the boot); the calls come from guest threads, with the front end's
// queue lock held for submit/fence/present (so in submission order).
#pragma once
#include <stdint.h>

#include "base/frame_link.h"
#include "nvn_cmd.h"
#include "nvn_layout.h"

typedef struct { uint64_t serial, gpu, size; uint8_t *mem; uint32_t flags; } GfxPool;
// A change of a virtual pool's mappings: size bytes from gpu now show the physical pool's bytes from phys_offset
// (phys_serial 0: unmapped).
typedef struct { uint64_t pool, gpu, phys_serial, phys_offset, size; } GfxMap;
typedef struct {
    uint64_t id;                 // run-unique (nvn_shader.c)
    int stage;                   // NVNshaderStage: VS 0, FS 1, GS 2, TCS 3, TES 4, CS 5, TASK 6, MESH 7
    const uint8_t *control;      // the NVN2 control section (NVN_SHADER_CONTROL bytes)
    const uint8_t *code;         // the code as the game stored it (graphics code starts with its 0x80-byte header)
    uint32_t control_size, code_size;
    uint8_t key[32];             // sha256 of control and code: the shader's name in build/shaders/
    const uint8_t *c1;           // bank 1: the shader's own constants, from its code area past the trim (NULL: none)
    uint32_t c1_size;
} GfxShader;
typedef struct { uint64_t serial; uint32_t stage_mask; uint64_t shader[8]; } GfxProgram;
typedef struct {
    uint64_t queue;              // the queue's serial
    NvnStream s;                 // resolved records (NVN_OP_RESOLVED)
    // The game's step it was submitted in (0: not known, a capture's) and whether that step shows a picture: what a
    // back end may leave out of a step without one (frame-pipeline.md#light-replay). Not in a capture.
    uint64_t step;
    int no_picture;
    // Who holds s.ops: a back end that reads them after submit returns keeps the owner instead of copying them
    // (gfx_stream_keep). NULL: the bytes are only there during submit.
    struct NvnRec *owner;
} GfxSubmit;
typedef struct {
    uint64_t window, frame;      // window serial; presents of that window so far
    uint32_t texview;            // the presented texture (an interned view)
    int32_t crop[4];             // x, y, w, h (w or h 0: the whole texture)
    uint64_t display_ns;         // when the console's display shows it (nvn_now_ns clock)
    int interval;
    FrameLink link;              // observer only, excluded from the capture format
    int replay;                  // recorded pictures have no live game pacing their production
    uint64_t period_ns;          // one display period (0: 1/60 s; 1/N s in a match at N steps a second). Not in a capture
} GfxPresent;
typedef struct {
    uint32_t texview;
    int32_t region[6];           // NVNcopyRegion: x, y, z, width, height, depth
    uint8_t *host;               // the CPU side: written by read_texels, read by write_texels
    uint64_t row_stride, image_stride;
} GfxTexels;
// Memory of an NVN pool that the host wrote outside NVN: a decoded movie picture in a decoder image pool whose memory
// is also a texture's (native images). A back end that keeps GPU copies of guest memory refreshes this range.
typedef struct {
    uint64_t gpu, size;          // the range (a CPU-visible pool's GPU address is its memory's own)
    const char *by;              // who wrote it ("video decoder")
} GfxHostWrite;

// The device's flags (NVNdeviceFlagBits: 0x10000 the Tegra X1's order inside a GOB) and its two modes, as the game
// set them: NVNdepthMode (0 near is -w, OpenGL's; 1 near is 0) and NVNwindowOriginMode (0 lower left; 1 upper left).
typedef struct { uint32_t flags; int depth_mode, window_origin; } GfxDevice;

typedef struct GfxBackend {
    const char *name;
    void (*device)(const GfxDevice *d);              // at nvnDeviceInitialize and at each mode change
    // objects, in the order the front end makes them
    void (*pool)(const GfxPool *p, int alive);       // made (alive 1) or finalized (0)
    void (*map)(const GfxMap *m);                    // nvnMemoryPoolMapVirtual, one request
    void (*texview)(uint32_t id, const NvnTexView *v);
    // nvnTexturePoolRegisterTexture, at every call (texview said the id first; an id the game registers again after its
    // pool was made again comes again). Any guest thread; NULL: a back end that does not use it. Not in a capture.
    // doc: docs/dev/reference/vk-formats.md#prepared-ahead
    void (*texture_registered)(uint32_t id, const NvnTexView *v);
    void (*sampler)(uint32_t id, const uint8_t *state);   // NVN_SAMPLER_STATE_BYTES (nvn_obj.h)
    void (*shader)(const GfxShader *s);
    void (*program)(const GfxProgram *p, int alive);
    // work
    void (*submit)(const GfxSubmit *s);
    uint64_t (*fence)(void);                         // a value reached once everything submitted so far is done
    uint64_t (*completed)(void);                     // the highest value reached
    int (*wait)(uint64_t value, uint64_t timeout_ns);   // 1 reached, 0 timed out
    // The game's syncs: the same values, reached once the work no longer uses the game's memory (its bytes copied, its
    // writes there done), which may be before the GPU has drawn it. doc: docs/dev/reference/vk-backend.md#frame-overlap
    uint64_t (*released)(void);
    int (*wait_released)(uint64_t value, uint64_t timeout_ns);
    void (*present)(const GfxPresent *p);
    void (*read_texels)(const GfxTexels *t);
    void (*write_texels)(const GfxTexels *t);
    void (*host_write)(const GfxHostWrite *w);       // any thread (the decoder's), no front-end lock held
    void (*finish)(void);                            // end of the run: write out what is pending
    // What a presented picture needs: the 95th percentile of the recent frames' time from the game's present call to
    // their work done on the GPU (ns), 0 while not known; NULL: a back end without the measure. slot-phase = follow's
    // target (frame-pipeline.md#pacing). Any thread.
    uint64_t (*present_cost)(void);
} GfxBackend;

// What the front end gives every back end (nvn_backend.c): guest memory behind a GPU address, the interned
// descriptions by id, the shaders by id, and the clock the front end's timestamps use.
uint8_t *gfx_gpu_to_host(uint64_t gpu, uint64_t *avail);   // NULL, *avail 0: no memory pool holds it
uint64_t gfx_gpu_virtual_bytes(uint64_t gpu);   // to the end of the virtual pool, including gaps, or 0
const NvnTexView *gfx_texview(uint32_t id);
const uint8_t *gfx_sampler(uint32_t id);
const GfxShader *gfx_shader(uint64_t id);
uint64_t gfx_now_ns(void);
// A submission's records lent to the back end (nvn_stream.c): inside submit, keep holds them; the same bytes stay at
// s.ops until drop, from any thread, once for each keep. check: nvn-share 2 compares them with the copy made at the
// submission (when: what has just read them, for the log). doc: docs/dev/reference/frame-pipeline.md#the-copies-of-a-recording
void gfx_stream_keep(struct NvnRec *owner);
void gfx_stream_check(const struct NvnRec *owner, const char *when);
void gfx_stream_drop(struct NvnRec *owner);
// Who answers these queries: the front end (default), or the replayer of a capture (runtime/gfx/replay), which plays the
// front end's part without the game. Set before the back end is made; NULL restores the front end.
typedef struct {
    uint8_t *(*gpu_to_host)(uint64_t gpu, uint64_t *avail);
    const NvnTexView *(*texview)(uint32_t id);
    const uint8_t *(*sampler)(uint32_t id);
    const GfxShader *(*shader)(uint64_t id);
    uint64_t (*now_ns)(void);
    uint64_t (*virtual_bytes)(uint64_t gpu);   // optional on hosts without paged memory
} GfxHost;
void gfx_host_set(const GfxHost *h);

// The active back end. Set once, before the first NVN call; NULL until then (fatal on first use).
void gfx_backend_set(const GfxBackend *b);
const GfxBackend *gfx_backend(void);
const GfxBackend *gfx_backend_if_set(void);   // NULL before gfx_backend_set (no fatal)
