// The NVN objects this runtime owns, and how they live in the game's memory. doc: docs/dev/reference/nvn-objects.md#object-model
//
// The game allocates every NVN object with its SDK's sizes and passes its address to the driver. Two kinds:
//  - plain data the driver only formats (builders, state objects, texture views, NVNbuffer, NVNevent, NVNsampler):
//    the game gets the driver's own lifted procedures for them, so their bytes are the console's (nvn_names.inc, D);
//  - objects with host state (device, memory pool, texture, texture and sampler pools, program, queue, sync, window,
//    command buffer): the object holds an 8-byte tag {magic, id} at a fixed offset and the record lives in a table
//    of this runtime. A copy of the object (engines copy textures by value) carries the tag and reaches the record;
//    a finalized object's id is stale (its generation changed) and fatal.
// Besides the tag, a host object writes the driver's fields that the driver's own code reads elsewhere (the memory
// pool's flags, GPU address, CPU mapping and size, read by the driver's NVNbuffer and NVNevent procedures), and the
// fields the game's inlined SDK code touches (the command buffer's cursor and end).
#pragma once
#include <stdint.h>

#include "nvn_api.h"
#include "nvn_layout.h"

typedef struct { uint32_t magic, id; } NvnTag;

typedef struct NvnFamily {
    const char *name;        // "texture"
    uint32_t magic;
    uint32_t tag_off;        // where the tag sits in the guest object
    uint32_t rec_size;       // sizeof the host record (it starts with NvnHead)
    PlatMutex lock;
    void **pages[1024];      // id & 0xfffff -> record, 1024 records a page
    uint32_t next;           // ids handed out so far (index 0 unused)
    uint32_t *free_ids;
    uint32_t nfree, free_cap;
    uint64_t live, made, copies;
} NvnFamily;

#define FAMILY_DEFINE(var, nm, mg, off, rec) \
    NvnFamily var = {.name = nm, .magic = mg, .tag_off = off, .rec_size = sizeof(rec)}

typedef struct NvnHead {
    void *guest;             // the object the record was initialized at
    uint32_t id;             // the tag's id: index | generation << 20
    uint32_t family_magic;
    uint64_t serial;         // run-unique, in creation order (captures name objects by it)
    char label[48];          // SetDebugLabel
} NvnHead;

// A new record for the guest object, tag written. Fatal when the table is full.
void *nvn_obj_new(NvnFamily *f, void *guest);
// The record of a guest object; fatal (naming proc) when the object holds no live tag of this family.
void *nvn_obj_get(NvnFamily *f, const void *guest, const char *proc);
void *nvn_obj_find(NvnFamily *f, const void *guest);   // NULL instead of fatal
void nvn_obj_free(NvnFamily *f, void *guest, const char *proc);
uint64_t nvn_serial_next(void);
void nvn_label(NvnHead *h, const char *s);
// Calls fn for each live record of the family (under its lock).
void nvn_obj_each(NvnFamily *f, void (*fn)(void *rec, void *ctx), void *ctx);

extern NvnFamily nvn_fam_device, nvn_fam_pool, nvn_fam_texture, nvn_fam_texpool, nvn_fam_samppool, nvn_fam_program,
    nvn_fam_queue, nvn_fam_sync, nvn_fam_window, nvn_fam_cmdbuf;

// ---- records
typedef struct NvnDevice {
    NvnHead h;
    int32_t flags, depth_mode, window_origin;
    uint64_t debug_cb, debug_data;   // nvnDeviceInstallDebugCallback (guest function, its data)
    int32_t debug_enable;
} NvnDevice;

typedef struct NvnPool {
    NvnHead h;
    uint32_t flags;
    uint8_t *mem;          // the game's memory behind the pool; NULL for a virtual pool
    uint64_t size, gpu;    // gpu == (uintptr_t)mem unless CPU_NO_ACCESS; a physical pool has none (0)
    uint8_t **pages;       // a virtual pool: the host memory each 64 KiB page maps (NULL unmapped)
} NvnPool;
#define NVN_SPARSE_PAGE 0x10000ull   // the granularity of virtual pool mappings

typedef struct NvnTexture {
    NvnHead h;
    NvnTexDesc d;          // what the texture is (nvn_layout.h)
    NvnLayout L;
    const void *pool;      // the NVNmemoryPool (guest) and the offset in it
    uint64_t offset, gpu, pool_serial;
    uint8_t *mem;          // host address of the storage
    uint8_t builder[0x68]; // the builder bytes it was made from (the driver's builder procedures read them)
} NvnTexture;

typedef struct NvnDescPool {   // texture or sampler pool
    NvnHead h;
    uint8_t *mem;          // descriptor memory: entry id at mem + id * 32
    const void *pool;      // the NVNmemoryPool (guest)
    uint64_t gpu, offset, pool_serial;
    int32_t count;
} NvnDescPool;

typedef struct NvnProgram {
    NvnHead h;
    int nstages;
    uint32_t stage_mask;           // bit per NVNshaderStage
    uint64_t shader[8];            // per stage: the shader's id (nvn_shader.c), 0 none
    int32_t sample_shading, subtile;
} NvnProgram;

typedef struct NvnSync {
    NvnHead h;
    int fenced;            // 0 until a queue (or a window's acquire) fences it
    uint64_t fence;        // the back end's value that signals it
    int32_t condition, flags;
} NvnSync;

typedef struct NvnWindow NvnWindow;
typedef struct NvnQueue NvnQueue;
typedef struct NvnCmdBuf NvnCmdBuf;

// The device record of a guest NVNdevice pointer may be NULL (object procedures take one only to check it).
NvnDevice *nvn_device_of(const void *guest, const char *proc);
NvnPool *nvn_pool_of(const void *guest, const char *proc);
NvnTexture *nvn_texture_of(const void *guest, const char *proc);
NvnProgram *nvn_program_of(const void *guest, const char *proc);
NvnSync *nvn_sync_of(const void *guest, const char *proc);

// ---- interned descriptions (nvn_texture.c, nvn_sampler.c): what a descriptor, a render target or a copy names.
// A texture view description: the texture's description plus the view applied to it, with its storage address. Ids
// start at 1 and never change for one description, whichever object or re-initialization produced it.
uint32_t nvn_texdesc_intern(const NvnTexture *t, const void *view);   // view: NVNtextureView or NULL
const NvnTexView *nvn_texdesc(uint32_t id);
uint32_t nvn_texdesc_count(void);
// A sampler state: the driver's NVNsamplerBuilder from +8 (= NVNsampler from +0x10): LOD clamp, LOD bias, maximum
// anisotropy, LOD snap, border color, then the packed filters, wrap modes, reduction and compare (nvn_descpool.c).
#define NVN_SAMPLER_STATE_BYTES 40
uint32_t nvn_samplerdesc_intern(const uint8_t *state);
const uint8_t *nvn_samplerdesc(uint32_t id);
uint32_t nvn_samplerdesc_count(void);

// The 32-byte descriptor this runtime writes in a texture or sampler pool's memory, in place of the hardware's.
#define NVN_DESC_TEXTURE 0x3154564eu   // "NVT1"
#define NVN_DESC_IMAGE 0x3149564eu     // "NVI1"
#define NVN_DESC_SAMPLER 0x3153564eu   // "NVS1"
typedef struct { uint32_t magic, desc; uint32_t pad[6]; } NvnDescriptor;
