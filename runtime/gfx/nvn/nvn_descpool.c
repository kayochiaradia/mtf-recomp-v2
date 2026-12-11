// NVNtexturePool and NVNsamplerPool: descriptor tables in pool memory. doc: docs/dev/reference/nvn-objects.md#descriptors
//
// What the console does: a pool is memory of 32-byte hardware descriptors; registering writes one; draws read them
// by the id in a texture handle (texture id | sampler id << 20).
// What we do: registering writes this runtime's own 32-byte descriptor (nvn_obj.h NvnDescriptor: a magic and the
// interned description's id) at the same place, so a copy of pool memory made by the game copies descriptors as on
// the console, and a back end reads the pool memory at draw time like the GPU. Entries never registered keep the
// game's bytes (on the console the driver's reserved first 256 of each pool hold its own descriptors).
// NVNsampler is the driver's own object (kind D): its state is its bytes from +0x10 (the builder's from +8).
#include <string.h>

#include "gfx_backend.h"
#include "nvn_obj.h"

#define DESC_BYTES 32

// NVNboolean nvn{Texture,Sampler}PoolInitialize(pool, const NVNmemoryPool *mem, ptrdiff_t offset, int count)
static void pool_init(Cpu *c, NvnFamily *f, const char *proc) {
    void *g = arg_p(c, 0);
    NvnPool *p = nvn_pool_of(arg_p(c, 1), proc);
    uint64_t off = arg_x(c, 2);
    int32_t n = nvn_arg_i32(c, 3);
    if (n < 0 || off > p->size || (uint64_t)n * DESC_BYTES > p->size - off)
        nvn_fail(proc, "%d descriptors at %#llx past the pool", n, (unsigned long long)off);
    if (!p->mem) nvn_fail(proc, "descriptors in a virtual memory pool are not implemented (the front end writes them)");
    if (nvn_obj_find(f, g)) nvn_obj_free(f, g, proc);
    NvnDescPool *d = nvn_obj_new(f, g);
    d->mem = p->mem + off, d->gpu = p->gpu + off, d->offset = off, d->pool_serial = p->h.serial, d->count = n;
    d->pool = arg_p(c, 1);
    rt_log("nvn: %s: %d descriptors at GPU %#llx (memory pool %llu + %#llx)", proc, n, (unsigned long long)d->gpu,
           (unsigned long long)p->h.serial, (unsigned long long)off);
    ret_x(c, 1);
}

#define TP(proc) NvnDescPool *d = nvn_obj_get(&nvn_fam_texpool, arg_p(c, 0), proc)
#define SP(proc) NvnDescPool *d = nvn_obj_get(&nvn_fam_samppool, arg_p(c, 0), proc)
NVN_HOST(nvnTexturePoolInitialize) { pool_init(c, &nvn_fam_texpool, "nvnTexturePoolInitialize"); }
NVN_HOST(nvnSamplerPoolInitialize) { pool_init(c, &nvn_fam_samppool, "nvnSamplerPoolInitialize"); }
NVN_HOST(nvnTexturePoolFinalize) { nvn_obj_free(&nvn_fam_texpool, arg_p(c, 0), "nvnTexturePoolFinalize"); }
NVN_HOST(nvnSamplerPoolFinalize) { nvn_obj_free(&nvn_fam_samppool, arg_p(c, 0), "nvnSamplerPoolFinalize"); }
NVN_HOST(nvnTexturePoolSetDebugLabel) { TP("nvnTexturePoolSetDebugLabel"); nvn_label(&d->h, arg_p(c, 1)); }
NVN_HOST(nvnSamplerPoolSetDebugLabel) { SP("nvnSamplerPoolSetDebugLabel"); nvn_label(&d->h, arg_p(c, 1)); }
NVN_HOST(nvnTexturePoolGetMemoryPool) { TP("nvnTexturePoolGetMemoryPool"); ret_x(c, (uint64_t)(uintptr_t)d->pool); }
NVN_HOST(nvnSamplerPoolGetMemoryPool) { SP("nvnSamplerPoolGetMemoryPool"); ret_x(c, (uint64_t)(uintptr_t)d->pool); }
NVN_HOST(nvnTexturePoolGetMemoryOffset) { TP("nvnTexturePoolGetMemoryOffset"); ret_x(c, d->offset); }
NVN_HOST(nvnSamplerPoolGetMemoryOffset) { SP("nvnSamplerPoolGetMemoryOffset"); ret_x(c, d->offset); }
NVN_HOST(nvnTexturePoolGetSize) { TP("nvnTexturePoolGetSize"); ret_x(c, (uint32_t)d->count); }
NVN_HOST(nvnSamplerPoolGetSize) { SP("nvnSamplerPoolGetSize"); ret_x(c, (uint32_t)d->count); }

static void write_desc(NvnDescPool *d, int32_t id, uint32_t magic, uint32_t desc, const char *proc) {
    if (id < 0 || id >= d->count) nvn_fail(proc, "id %d outside the pool's %d descriptors", id, d->count);
    NvnDescriptor e = {magic, desc, {0}};
    memcpy(d->mem + (uint64_t)id * DESC_BYTES, &e, sizeof e);
}

// void nvnTexturePoolRegister{Texture,Image}(const NVNtexturePool *pool, int id, const NVNtexture *t,
// const NVNtextureView *view)
// A texture (not an image: the GPU writes those) is told to the back end at each registration, so it can prepare the
// contents before the first draw (doc: docs/dev/reference/vk-formats.md#prepared-ahead).
static void register_texture(Cpu *c, uint32_t magic, const char *proc) {
    TP(proc);
    NvnTexture *t = nvn_texture_of(arg_p(c, 2), proc);
    uint32_t id = nvn_texdesc_intern(t, arg_p(c, 3));
    write_desc(d, nvn_arg_i32(c, 1), magic, id, proc);
    const GfxBackend *be = gfx_backend();
    if (magic == NVN_DESC_TEXTURE && be->texture_registered) be->texture_registered(id, nvn_texdesc(id));
}
NVN_HOST(nvnTexturePoolRegisterTexture) { register_texture(c, NVN_DESC_TEXTURE, "nvnTexturePoolRegisterTexture"); }
NVN_HOST(nvnTexturePoolRegisterImage) { register_texture(c, NVN_DESC_IMAGE, "nvnTexturePoolRegisterImage"); }

// void nvnSamplerPoolRegisterSampler(const NVNsamplerPool *pool, int id, const NVNsampler *sampler)
NVN_HOST(nvnSamplerPoolRegisterSampler) {
    SP("nvnSamplerPoolRegisterSampler");
    const uint8_t *s = arg_p(c, 2);
    if (!s) nvn_fail("nvnSamplerPoolRegisterSampler", "NULL sampler");
    write_desc(d, nvn_arg_i32(c, 1), NVN_DESC_SAMPLER, nvn_samplerdesc_intern(s + 0x10), "nvnSamplerPoolRegisterSampler");
}

// void nvnSamplerPoolRegisterSamplerBuilder(const NVNsamplerPool *pool, int id, const NVNsamplerBuilder *builder)
NVN_HOST(nvnSamplerPoolRegisterSamplerBuilder) {
    SP("nvnSamplerPoolRegisterSamplerBuilder");
    const uint8_t *b = arg_p(c, 2);
    if (!b) nvn_fail("nvnSamplerPoolRegisterSamplerBuilder", "NULL builder");
    write_desc(d, nvn_arg_i32(c, 1), NVN_DESC_SAMPLER, nvn_samplerdesc_intern(b + 8), "nvnSamplerPoolRegisterSamplerBuilder");
}
