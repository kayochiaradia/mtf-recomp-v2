// NVNtexture and the texture builder's storage questions. doc: docs/dev/reference/nvn-objects.md#textures
//
// What the console does: the builder's storage size and alignment come from the GPU's block-linear layout and the
// memory kind the GPU picks (the driver asks NvRm: tools/survey/nvn_driver.py shows its storage procedures read the
// GPU device); a texture is a descriptor over pool memory.
// What we do: the size and alignment come from the ported layout model (nvn_layout.c, validated on another NVN2
// game's driver by mkw-recomp); the builder procedures that depend on the builder alone stay the driver's (raw
// storage class, ZCull storage size, sparse tile layout: kind D, and the texture's own forms call them with the
// builder the texture was made from). The builder fields are read at the driver's offsets:
//   +0x08 device  +0x10 pool  +0x18 offset  +0x20 flags  +0x24 target  +0x28/+0x2c/+0x30 width/height/depth
//   +0x34 levels  +0x38 format  +0x3c samples  +0x40 swizzle[4]  +0x50 depth-stencil mode
//   +0x54 packaged layout (bits 0-3 set, 4-11 its byte 0)  +0x58 stride  +0x60 packaged texture data
#include <string.h>

#include "gfx_backend.h"
#include "nvn_obj.h"

#define TB_BYTES 0x68

static int32_t rd32(const uint8_t *b, int off) { int32_t v; memcpy(&v, b + off, 4); return v; }
static uint64_t rd64(const uint8_t *b, int off) { uint64_t v; memcpy(&v, b + off, 8); return v; }

static NvnTexDesc desc_of(const uint8_t *b) {
    NvnTexDesc d;
    memset(&d, 0, sizeof d);
    d.flags = rd32(b, 0x20), d.target = rd32(b, 0x24);
    d.width = (uint32_t)rd32(b, 0x28), d.height = (uint32_t)rd32(b, 0x2c), d.depth = (uint32_t)rd32(b, 0x30);
    d.levels = (uint32_t)rd32(b, 0x34), d.format = rd32(b, 0x38), d.samples = rd32(b, 0x3c);
    for (int i = 0; i < 4; i++) d.swizzle[i] = rd32(b, 0x40 + 4 * i);
    d.ds_mode = rd32(b, 0x50);
    uint16_t pkg;
    memcpy(&pkg, b + 0x54, 2);
    d.has_pkg = (pkg & 0xF) != 0, d.pkg_byte0 = (uint8_t)(pkg >> 4);
    d.stride = (uint32_t)rd32(b, 0x58);
    return d;
}

static NvnLayout layout_of(const NvnTexDesc *d, const char *proc) {
    NvnLayout L;
    nvn_layout(d, &L);
    if (!L.bpb) nvn_fail(proc, "format %#x has no layout here (nvn_layout.c)", d->format);
    return L;
}

// size_t nvnTextureBuilderGetStorageSize(const NVNtextureBuilder *b)
NVN_HOST(nvnTextureBuilderGetStorageSize) {
    NvnTexDesc d = desc_of(arg_p(c, 0));
    ret_x(c, layout_of(&d, "nvnTextureBuilderGetStorageSize").size);
}
NVN_HOST(nvnTextureBuilderGetStorageAlignment) {
    NvnTexDesc d = desc_of(arg_p(c, 0));
    ret_x(c, layout_of(&d, "nvnTextureBuilderGetStorageAlignment").align);
}
// NVNstorageClass: what a virtual pool's pages must be to hold the texture. Taken from mkw-recomp (0 for a buffer
// texture, 1 otherwise); the driver asks the GPU (docs/dev/reference/nvn-objects.md#textures, known problems).
static uint64_t storage_class(const NvnTexDesc *d) { return d->target == 10 ? 0 : 1; }
NVN_HOST(nvnTextureBuilderGetStorageClass) { NvnTexDesc d = desc_of(arg_p(c, 0)); ret_x(c, storage_class(&d)); }

// The offset of a view's first level and layer in the storage.
static uint64_t view_offset(const NvnTexDesc *d, const NvnLayout *L, const uint8_t *view) {
    uint64_t f = 0;
    if (view) memcpy(&f, view, 8);
    uint64_t off = (f >> 56 & 1) ? nvn_layout_level_offset(d, (unsigned)(f >> 32 & 0xFF)) : 0;
    if (f >> 57 & 1) off += (f & 0xFFFF) * L->layer_size;
    return off;
}
NVN_HOST(nvnTextureBuilderGetViewOffset) {
    NvnTexDesc d = desc_of(arg_p(c, 0));
    NvnLayout L = layout_of(&d, "nvnTextureBuilderGetViewOffset");
    ret_x(c, view_offset(&d, &L, arg_p(c, 1)));
}

// ---- textures
#define TEX(proc) NvnTexture *t = nvn_texture_of(arg_p(c, 0), proc)

// NVNboolean nvnTextureInitialize(NVNtexture *t, const NVNtextureBuilder *b)
NVN_HOST(nvnTextureInitialize) {
    void *g = arg_p(c, 0);
    const uint8_t *b = arg_p(c, 1);
    if (nvn_obj_find(&nvn_fam_texture, g)) {   // the console allows re-initializing: the old one is gone
        nvn_note("nvnTextureInitialize", "a texture initialized again without Finalize");
        nvn_obj_free(&nvn_fam_texture, g, "nvnTextureInitialize");
    }
    NvnTexDesc d = desc_of(b);
    NvnLayout L = layout_of(&d, "nvnTextureInitialize");
    const void *pool = (const void *)(uintptr_t)rd64(b, 0x10);
    uint64_t off = rd64(b, 0x18);
    NvnPool *p = nvn_pool_of(pool, "nvnTextureInitialize");
    if (off > p->size || L.size > p->size - off)
        nvn_fail("nvnTextureInitialize", "%ux%u format %#x: %#llx bytes at %#llx past its pool of %#llx", d.width, d.height,
                 d.format, (unsigned long long)L.size, (unsigned long long)off, (unsigned long long)p->size);
    NvnTexture *t = nvn_obj_new(&nvn_fam_texture, g);
    t->d = d, t->L = L, t->pool = pool, t->offset = off, t->gpu = p->gpu + off, t->pool_serial = p->h.serial;
    t->mem = p->mem ? p->mem + off : NULL;   // a virtual pool's storage is wherever its pages map
    memcpy(t->builder, b, TB_BYTES);
    const void *pkg = (const void *)(uintptr_t)rd64(b, 0x60);
    if (pkg) nvn_gpu_write(t->gpu, pkg, L.size, "nvnTextureInitialize");   // packaged data: already in the GPU's layout
    ret_x(c, 1);
}

NVN_HOST(nvnTextureFinalize) { nvn_obj_free(&nvn_fam_texture, arg_p(c, 0), "nvnTextureFinalize"); }
NVN_HOST(nvnTextureSetDebugLabel) { TEX("nvnTextureSetDebugLabel"); nvn_label(&t->h, arg_p(c, 1)); }
NVN_HOST(nvnTextureGetFlags) { TEX("nvnTextureGetFlags"); ret_x(c, (uint32_t)t->d.flags); }
NVN_HOST(nvnTextureGetTarget) { TEX("nvnTextureGetTarget"); ret_x(c, (uint32_t)t->d.target); }
NVN_HOST(nvnTextureGetWidth) { TEX("nvnTextureGetWidth"); ret_x(c, t->d.width); }
NVN_HOST(nvnTextureGetHeight) { TEX("nvnTextureGetHeight"); ret_x(c, t->d.height); }
NVN_HOST(nvnTextureGetDepth) { TEX("nvnTextureGetDepth"); ret_x(c, t->d.depth); }
NVN_HOST(nvnTextureGetLevels) { TEX("nvnTextureGetLevels"); ret_x(c, t->d.levels); }
NVN_HOST(nvnTextureGetFormat) { TEX("nvnTextureGetFormat"); ret_x(c, (uint32_t)t->d.format); }
NVN_HOST(nvnTextureGetSamples) { TEX("nvnTextureGetSamples"); ret_x(c, (uint32_t)t->d.samples); }
NVN_HOST(nvnTextureGetDepthStencilMode) { TEX("nvnTextureGetDepthStencilMode"); ret_x(c, (uint32_t)t->d.ds_mode); }
NVN_HOST(nvnTextureGetStride) { TEX("nvnTextureGetStride"); ret_x(c, t->d.stride); }
NVN_HOST(nvnTextureGetStorageSize) { TEX("nvnTextureGetStorageSize"); ret_x(c, t->L.size); }
NVN_HOST(nvnTextureGetStorageClass) { TEX("nvnTextureGetStorageClass"); ret_x(c, storage_class(&t->d)); }
NVN_HOST(nvnTextureGetTextureAddress) { TEX("nvnTextureGetTextureAddress"); ret_x(c, t->gpu); }
NVN_HOST(nvnTextureGetMemoryPool) { TEX("nvnTextureGetMemoryPool"); ret_x(c, (uint64_t)(uintptr_t)t->pool); }
NVN_HOST(nvnTextureGetMemoryOffset) { TEX("nvnTextureGetMemoryOffset"); ret_x(c, t->offset); }
NVN_HOST(nvnTextureGetViewOffset) { TEX("nvnTextureGetViewOffset"); ret_x(c, view_offset(&t->d, &t->L, arg_p(c, 1))); }

// void nvnTextureGetSwizzle(const NVNtexture *t, NVNtextureSwizzle *r, *g, *b, *a)
NVN_HOST(nvnTextureGetSwizzle) {
    TEX("nvnTextureGetSwizzle");
    for (int i = 0; i < 4; i++) {
        int32_t *out = arg_p(c, 1 + i);
        if (out) *out = t->d.swizzle[i];
    }
}

// NVNboolean nvnTextureCompare(const NVNtexture *a, const NVNtexture *b): the same texture over the same storage.
NVN_HOST(nvnTextureCompare) {
    const NvnTexture *a = nvn_texture_of(arg_p(c, 0), "nvnTextureCompare"), *b = nvn_texture_of(arg_p(c, 1), "nvnTextureCompare");
    ret_x(c, a->gpu == b->gpu && !memcmp(&a->d, &b->d, sizeof a->d));
}

// The texture forms of the driver's builder-only procedures run the driver's code on the texture's builder.
static uint64_t on_builder(Cpu *c, const char *driver_proc, int nargs) {
    TEX(driver_proc);
    return rt_call(c, nvn_driver_proc(driver_proc), nargs, (uint64_t)(uintptr_t)t->builder, arg_x(c, 1));
}
NVN_HOST(nvnTextureGetRawStorageClass) { ret_x(c, on_builder(c, "nvnTextureBuilderGetRawStorageClass", 1)); }
NVN_HOST(nvnTextureGetZCullStorageSize) { ret_x(c, on_builder(c, "nvnTextureBuilderGetZCullStorageSize", 1)); }
NVN_HOST(nvnTextureGetSparseTileLayout) { on_builder(c, "nvnTextureBuilderGetSparseTileLayout", 2); }

// ---- CPU access to texels: the console's driver swizzles on the CPU; here the back end does (gfx_backend.h).
// void nvnTexture{Read,Write}Texels[Strided](const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r,
// void *data[, ptrdiff_t row_stride, ptrdiff_t image_stride])
static void texels(Cpu *c, int write, int strided, const char *proc) {
    TEX(proc);
    const int32_t *r = arg_p(c, 2);
    if (!r || !arg_p(c, 3)) nvn_fail(proc, "NULL region or data");
    GfxTexels x = {.texview = nvn_texdesc_intern(t, arg_p(c, 1)), .host = arg_p(c, 3)};
    memcpy(x.region, r, sizeof x.region);
    x.row_stride = strided ? arg_x(c, 4) : 0, x.image_stride = strided ? arg_x(c, 5) : 0;
    if (write) gfx_backend()->write_texels(&x);
    else gfx_backend()->read_texels(&x);
}
NVN_HOST(nvnTextureReadTexels) { texels(c, 0, 0, "nvnTextureReadTexels"); }
NVN_HOST(nvnTextureReadTexelsStrided) { texels(c, 0, 1, "nvnTextureReadTexelsStrided"); }
NVN_HOST(nvnTextureWriteTexels) { texels(c, 1, 0, "nvnTextureWriteTexels"); }
NVN_HOST(nvnTextureWriteTexelsStrided) { texels(c, 1, 1, "nvnTextureWriteTexelsStrided"); }
// Cache maintenance after CPU texel access: coherent host memory; the texture is checked.
NVN_HOST(nvnTextureFlushTexels) { nvn_texture_of(arg_p(c, 0), "nvnTextureFlushTexels"); }
NVN_HOST(nvnTextureInvalidateTexels) { nvn_texture_of(arg_p(c, 0), "nvnTextureInvalidateTexels"); }
