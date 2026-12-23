// Textures: a Vulkan image per texture storage, views per use, contents from guest memory.
// doc: docs/dev/reference/vk-backend.md#textures
//
// The game's textures live in its memory pools, block-linear (vk_swz.c) or pitch-linear. A Vulkan image is made for
// a storage (GPU address and shape) the first time a draw, a copy or a clear uses one of its views, and filled from
// guest memory then (vk_tex_prepare, on the replay thread, outside a render pass). From the moment the GPU writes it
// (a render target, a storage image, a copy or clear destination) the image is the texture and memory is not read
// again. A texture the GPU never wrote and whose pool the CPU can write is checked once a submission by a hash of its
// storage in 64 KiB chunks; changed chunks are uploaded again (the game writing glyphs into its font texture: checked
// once a frame, a glyph written after the frame's first check reached the SDF pass empty, the letter missing for
// good). A host write (a movie picture) marks the textures it overlaps. A GPU write into a texture's storage through
// a buffer (the game streams its pre-swizzled textures into CPU-invisible pools with CopyBufferToBuffer) marks it
// too: it is read again from memory once the GPU has done that write.
//
// ASTC on a GPU that cannot sample it (desktop NVIDIA, AMD, Intel): an RGBA8 image (sRGB for the sRGB formats), its
// blocks decoded on the CPU at each upload (vk_astc.c). The game's tutorial court uses three (measured 2026-12-07).
//
// An image lives as long as the memory pool of its storage: when the game finalizes the pool, vk_tex_gc.c detaches
// the images in it between two jobs (vk_tex_detach) and destroys them once the GPU is done (vk_tex_free); until
// 2026-12-10 they stayed to the end of the run, about 1.1 GiB more for every court load.
//
// Not done (logged once each, with the texture): depth/stencil and multisampled contents from memory (the image starts
// cleared: the game draws them before reading), buffer textures, copies between buffers and decoded ASTC textures,
// and the contents of a GPU-written texture seen through a storage of another shape ("alias").
//
// With --vk-tex-prefetch 1 (vk_tex_prefetch.c) an image may be made before its first use (vk_tex_adopt), and a first
// use may take contents a helper thread prepared (vk_tex_contents); the checks above apply to both as they are.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem_account.h"
#include "nvn/nvn.h"
#include "nvn/nvn_obj.h"
#include "vk_astc.h"
#include "vk_int.h"
#include "vk_light_rule.h"
#include "vk_view_pass.h"
#include "vk_scene.h"
#include "vk_tex_index.h"
#include "vk_target_ahead.h"
#include "vk_tex_prefetch.h"

enum { CHUNK = VK_TEX_HASH_CHUNK, MAX_VIEWS = 6, ASTC_STRIP_BLOCKS = 4096 };

typedef struct BlitImage {
    VkFormat format;
    VkImage image;
    VkAlloc allocation;
    struct BlitImage *next;
} BlitImage;

typedef struct IdEntry IdEntry;
typedef struct { char type[24]; VkTexView v; int bad; } ViewSlot;
typedef struct TexViews {
    IdEntry *entry;
    ViewSlot slots[MAX_VIEWS];
    int count;
    struct TexViews *next;
} TexViews;

struct VkTex {
    uint64_t gpu, size;
    NvnTexDesc d;                 // the texture's description, its packaged layout forced to the storage's tiles
    NvnLayout L;
    VkImage image;
    BlitImage *blit_images;       // formatted transfer images for blits through reinterpreted colour views
    VkAlloc a;
    VkFormat format;              // the image's format
    VkImageType type;
    uint32_t w, h, depth, layers, levels, samples;
    VkImageAspectFlags aspect;
    VkImageUsageFlags usage;      // what the image was made for (a view asks for a part of it)
    int cube, fresh, gpu_written, cpu_visible, skip_upload;
    int astc;                     // ASTC blocks decoded to RGBA8 on upload (the device cannot sample ASTC)
    uint64_t checked_frame, *chunk_hash, dirty_lo, dirty_hi;
    uint64_t write_stamp;         // mirror resets seen at the last check of this storage
    uint64_t wait_seq;            // a GPU buffer write into the storage: read again once this job completed
    uint64_t pool_serial;         // the pool its storage was in when the image was made (0: none)
    uint64_t used_frame;          // the last job that looked one of its views up (the account's idle rows)
    uint32_t nchunks;
    TexViews *views;              // allocated on use and owned by the image until the GPU is done
    int prefetched;               // made ahead (vk_tex_adopt): 1 no view looked up yet, 2 its first use, 3 checked since
    LightTarget light;            // the light replay's (vk_light_rule.h): the steps that drew into it, what was left out
    VkTex *next;
};

// failed: the description has no storage (logged once); a view type that cannot be made fails alone (ViewSlot.bad)
struct IdEntry { NvnTexView desc; int known; VkTex *tex; TexViews *views; int failed; };

// The view ids' entries, in pages of ID_PAGE that never move. The replay thread keeps pointers to views (an open
// pass's attachments, VkRec color and depth) across later calls while a guest thread describes new ids; one array
// grown by realloc moved them, and the next draw read a freed view (a crash in vk_exec_bind.c note_feedback, measured
// 2026-12-08; docs/dev/symptoms.md).
enum { ID_PAGE = 1024 };
static IdEntry **g_pages;
static uint32_t g_npages;
static VkTexIndex g_texs;          // live storages only. The completion thread frees detached lists.
static PlatMutex g_lock;           // g_pages, g_texs: the guest thread notes views, the replay thread uses them
static int g_x1;
static uint64_t g_frame = 1;
static uint64_t g_made;             // images made in the run (replay thread)
static uint64_t g_images, g_bytes, g_uploads, g_upload_bytes, g_hashed_bytes, g_hash_ns, g_reuploads, g_aliases;
static uint64_t g_clean_bytes, g_clean_ns;
static uint64_t g_zero_images, g_zero_bytes, g_gathered, g_gathered_bytes;
static uint64_t g_first_clears, g_first_bytes;
static uint64_t g_astc_ns, g_astc_texels;   // ASTC decoded on the CPU
static uint64_t g_recording, g_gpu_refreshes, g_gpu_late;   // the job being recorded; buffer-written textures
static uint64_t g_pf_drawn, g_pf_changed, g_pf_never;       // images made ahead: used, memory changed first, freed unused

void vk_tex_set_gob_order(int x1) { g_x1 = x1; }

int vk_tex_astc_decoded(int nvn_format) {   // an ASTC format this device cannot sample
    const VkFmt *f = vk_format(nvn_format);
    if (f->vk < VK_FORMAT_ASTC_4x4_UNORM_BLOCK || f->vk > VK_FORMAT_ASTC_12x12_SRGB_BLOCK) return 0;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.pd, f->vk, &fp);
    return !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
}

// Id's entry, with g_lock held: NULL when its page was never made (make 0) or cannot be (make 1, logged by the caller).
static IdEntry *id_entry(uint32_t id, int make) {
    uint32_t p = id / ID_PAGE;
    if (p >= g_npages) {
        if (!make) return NULL;
        uint32_t n = g_npages ? g_npages : 16;
        while (n <= p) n *= 2;   // p < 2^22
        IdEntry **pages = realloc(g_pages, n * sizeof *pages);   // only the page list moves
        if (!pages) return NULL;
        memset(pages + g_npages, 0, (n - g_npages) * sizeof *pages);
        g_pages = pages, g_npages = n;
    }
    if (!g_pages[p] && make) g_pages[p] = calloc(ID_PAGE, sizeof **g_pages);
    return g_pages[p] ? &g_pages[p][id % ID_PAGE] : NULL;
}

static VkTex *find_storage(const NvnTexView *v);

void vk_tex_note_view(uint32_t id, const NvnTexView *v) {
    plat_mutex_lock(&g_lock);
    IdEntry *e = id_entry(id, 1);
    if (e) e->desc = *v, e->known = 1;
    int stored = vk_format(v->d.format)->flags & VKF_DEPTH ? find_storage(v) != NULL : 0;
    plat_mutex_unlock(&g_lock);
    if (!e) rt_fatal("vk tex: no memory for texture view %u", id);
    vk_tex_prefetch_depth(v, stored);
    vk_target_ahead_note(v, stored);
}

// ---- the shape of an image for a texture
static VkImageType image_type(int target) {
    return target == NVN_TEXTURE_TARGET_1D || target == NVN_TEXTURE_TARGET_1D_ARRAY ? VK_IMAGE_TYPE_1D
         : target == NVN_TEXTURE_TARGET_3D                                           ? VK_IMAGE_TYPE_3D
                                                                                     : VK_IMAGE_TYPE_2D;
}

// Two texture formats one image holds (MUTABLE_FORMAT: each view reads the bytes in its own format): the same, or
// both uncompressed colour formats of one texel size. The game makes two textures at one storage that differ only so:
// its tutorial match renders the scene to an sRGB RGBA8 texture and its anti-aliasing pass samples the same memory as
// a UNORM RGBA8 texture (measured 2026-12-07, --vk-trace of the tutorial: two images, the second never written, the
// match black on screen).
static int formats_alias(int a, int b) {
    if (a == b) return 1;
    const VkFmt *x = vk_format(a), *y = vk_format(b);
    const int other = VKF_DEPTH | VKF_STENCIL | VKF_COMPRESSED;
    return x->bpb && x->bpb == y->bpb && !(x->flags & other) && !(y->flags & other);
}

static int same_storage(const VkTex *t, const NvnTexView *v) {   // doc: docs/dev/reference/vk-backend.md#textures
    const NvnTexDesc *d = &v->d;
    return t->gpu == v->gpu && t->d.target == d->target && formats_alias(t->d.format, d->format) && t->d.width == d->width &&
           t->d.height == d->height && t->d.depth == d->depth && t->d.levels == d->levels &&
           t->d.samples == d->samples && t->L.tile_h == v->L.tile_h && t->L.tile_d == v->L.tile_d;
}

// A format of the same size whose values are the same bits for a storage image the shader declares with the other
// component type: the translator's SULD/SUST use float images (bits cast), its atomics r32ui (sm86/glsl/tex.py).
static VkFormat storage_twin(VkFormat f, int want_uint) {
    static const VkFormat T[][3] = {   // float, uint, sint
        {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT},
        {VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT},
        {VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT},
    };
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++)
            if (T[i][k] == f) return want_uint ? T[i][1] : T[i][0];
    return VK_FORMAT_UNDEFINED;
}

// The 32-bit-per-texel unsigned format of a size (the storage-capable member of every size class).
static VkFormat uint_of_size(uint32_t bpb) {
    return bpb == 4 ? VK_FORMAT_R32_UINT : bpb == 8 ? VK_FORMAT_R32G32_UINT : bpb == 16 ? VK_FORMAT_R32G32B32A32_UINT
         : bpb == 2 ? VK_FORMAT_R16_UINT : bpb == 1 ? VK_FORMAT_R8_UINT : VK_FORMAT_UNDEFINED;
}

// The storage's shape as its image has it: what make_tex and vk_tex_contents (any thread) both use, no Vulkan call.
static void shape(VkTex *t, const NvnTexView *v) {
    t->gpu = v->gpu, t->d = v->d, t->L = v->L, t->size = v->L.size;
    t->d.has_pkg = 1, t->d.pkg_byte0 = (uint8_t)(v->L.tile_h | v->L.tile_d << 4);   // the layout as interned
    t->type = image_type(v->d.target);
    t->w = v->d.width ? v->d.width : 1;
    t->h = t->type == VK_IMAGE_TYPE_1D ? 1 : (v->d.height ? v->d.height : 1);
    t->depth = t->type == VK_IMAGE_TYPE_3D ? (v->d.depth ? v->d.depth : 1) : 1;
    t->layers = t->type == VK_IMAGE_TYPE_3D ? 1 : (v->L.layers ? v->L.layers : 1);
    t->levels = v->d.levels ? v->d.levels : 1;
    t->samples = v->d.samples > 1 ? (uint32_t)v->d.samples : 1;
}

// doc: docs/dev/reference/vk-backend.md#optional-scene-quality
static int larger_cascades(VkTex *t, VkImageCreateInfo ci, VkMemoryRequirements *req) {
    if (t->w != 1024 || t->h != 1024 || t->layers != 4 || t->levels != 1 || t->samples != 1 ||
        t->type != VK_IMAGE_TYPE_2D || vk_format(t->d.format)->vk != VK_FORMAT_X8_D24_UNORM_PACK32 ||
        !vk_shadow_hd()) return 0;
    VkImageFormatProperties props;
    if (vkGetPhysicalDeviceImageFormatProperties(g_vk.pd, ci.format, ci.imageType, ci.tiling, ci.usage, ci.flags,
            &props) != VK_SUCCESS || props.maxExtent.width < 2048 || props.maxExtent.height < 2048 ||
        g_vk.caps.limits.maxFramebufferWidth < 2048 || g_vk.caps.limits.maxFramebufferHeight < 2048) return 0;
    ci.extent.width = ci.extent.height = 2048;
    if (vkCreateImage(g_vk.dev, &ci, NULL, &t->image) != VK_SUCCESS) return 0;
    vkGetImageMemoryRequirements(g_vk.dev, t->image, req);
    if (!vk_mem_alloc_image(req, ci.usage, &t->a, "texture") ||
        vkBindImageMemory(g_vk.dev, t->image, t->a.mem, t->a.off) != VK_SUCCESS) {
        vkDestroyImage(g_vk.dev, t->image, NULL);
        vk_mem_free(&t->a);
        t->image = VK_NULL_HANDLE;
        t->a = (VkAlloc){0};
        rt_log("vk tex: cannot allocate larger shadows, keeping original resolution");
        return 0;
    }
    t->w = t->h = 2048;
    rt_log("vk tex: cascaded shadows 2048x2048, 4 layers");
    return 1;
}

// doc: docs/dev/reference/vk-backend.md#textures
// Cube-compatible: any square storage of 6 or more layers (a cube view may read a 2D array texture in NVN).
static int is_cube(const VkTex *t) { return t->type == VK_IMAGE_TYPE_2D && t->w == t->h && t->layers >= 6; }

// The image of a storage whose shape and format t has: any thread, no object made.
static VkImageCreateInfo image_info(const VkTex *t, const NvnTexView *v, const VkFmt *fmt) {
    int storage_ok;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = (t->cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0) |
               (fmt->flags & (VKF_DEPTH | VKF_STENCIL) ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) |
               (t->type == VK_IMAGE_TYPE_3D ? VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT : 0);   // slices as targets
    ci.imageType = t->type, ci.format = t->format, ci.extent = (VkExtent3D){t->w, t->h, t->depth};
    ci.mipLevels = t->levels, ci.arrayLayers = t->layers, ci.samples = (VkSampleCountFlagBits)t->samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL, ci.usage = vk_format_usage(t->format, fmt, &storage_ok);
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!storage_ok && (v->d.flags & NVN_TEXTURE_FLAGS_IMAGE) && (ci.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) &&
        !(fmt->flags & VKF_COMPRESSED)) {   // an image texture whose own format cannot be one (sRGB): through a view
        int ok2;
        VkFormat u = uint_of_size(fmt->bpb);
        if (u && (vk_format_usage(u, vk_format(0), &ok2), ok2))
            ci.flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT, ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (t->samples > 1) ci.usage &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT;
    return ci;
}

// The description make_tex would give v's image (vk_target_ahead.c); 0: v has none.
int vk_tex_image_info(const NvnTexView *v, VkImageCreateInfo *ci) {
    VkTex t = {0};
    int sub;
    shape(&t, v);
    t.format = vk_format_image(v->d.format, &sub);
    t.cube = is_cube(&t);
    if (t.format == VK_FORMAT_UNDEFINED || vk_tex_astc_decoded(v->d.format)) return 0;
    *ci = image_info(&t, v, vk_format(v->d.format));
    return 1;
}

static VkTex *make_tex(const NvnTexView *v, const char *what) {
    VkTex *t = calloc(1, sizeof *t);
    shape(t, v);
    const VkFmt *fmt = vk_format(v->d.format);
    int sub = 0;
    t->format = vk_format_image(v->d.format, &sub);
    if (vk_tex_astc_decoded(v->d.format)) {   // doc: docs/dev/reference/vk-backend.md#textures
        t->format = fmt->flags & VKF_SRGB ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        t->astc = 1;
    }
    t->aspect = vk_format_aspect(v->d.format);
    t->cube = is_cube(t);
    t->fresh = 1;
    int pf = vk_pool_flags(v->gpu);
    t->pool_serial = vk_pool_serial(v->gpu), t->used_frame = g_frame;
    t->cpu_visible = pf >= 0 && !(pf & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS);
    t->skip_upload = (fmt->flags & (VKF_DEPTH | VKF_STENCIL)) || t->samples > 1 || !fmt->bpb;
    if (t->format == VK_FORMAT_UNDEFINED || v->d.target == NVN_TEXTURE_TARGET_BUFFER) {
        rt_log("vk tex: %s: texture format %s (%#x) target %d at %#llx has no Vulkan image here", what,
               vk_format_name(v->d.format), v->d.format, v->d.target, (unsigned long long)v->gpu);
        free(t);
        return NULL;
    }
    VkImageCreateInfo ci = image_info(t, v, fmt);
    VkMemoryRequirements r;
    int bound = larger_cascades(t, ci, &r);
    if (!bound && (fmt->flags & VKF_DEPTH) && (vk_tex_take_depth(&ci, &t->image, &t->a) || vk_target_ahead_take(&ci, &t->image, &t->a)))
        bound = 1, r.size = t->a.size;
    if (!bound && (!(ci.usage & VK_IMAGE_USAGE_SAMPLED_BIT) || vkCreateImage(g_vk.dev, &ci, NULL, &t->image) != VK_SUCCESS)) {
        rt_log("vk tex: %s: the device cannot make a %ux%ux%u %s image (%u levels, %u layers, %u samples)", what, t->w,
               t->h, t->depth, vk_format_name(v->d.format), t->levels, t->layers, t->samples);
        free(t);
        return NULL;
    }
    if (!bound) {
        vkGetImageMemoryRequirements(g_vk.dev, t->image, &r);
        // ASTC decoded to RGBA8 could be drawn into and never is: a texture's priority
        if (!vk_mem_alloc_image_wait(&r, t->astc ? 0 : ci.usage, &t->a, "texture"))
            rt_fatal("vk: out of GPU memory for a %ux%u %s texture (%llu MiB in use): lower other programs' GPU use",
                     t->w, t->h, vk_format_name(v->d.format), (unsigned long long)(vk_mem_device_bytes() >> 20));
        VK_CHECK(vkBindImageMemory(g_vk.dev, t->image, t->a.mem, t->a.off));
    }
    t->usage = ci.usage;
    vk_name(VK_OBJECT_TYPE_IMAGE, (uint64_t)t->image, "tex %#llx %ux%u %s", (unsigned long long)v->gpu, t->w, t->h,
            vk_format_name(v->d.format));
    __atomic_add_fetch(&g_images, 1, __ATOMIC_RELAXED), __atomic_add_fetch(&g_bytes, r.size, __ATOMIC_RELAXED);
    g_made++;
    if (sub) rt_log("vk tex: %s stored as %d (packed 24-bit depth missing on this device)", vk_format_name(v->d.format),
                    (int)t->format);
    return t;
}

// doc: docs/dev/reference/vk-backend.md#texture-addresses
static VkTex *find_storage(const NvnTexView *v) {
    for (size_t i = vk_tex_lower(&g_texs, v->gpu); i < g_texs.count && g_texs.ranges[i].start == v->gpu; i++) {
        VkTex *t = g_texs.ranges[i].tex;
        if (same_storage(t, v)) return t;
    }
    return NULL;
}

static VkTex *new_storage(const NvnTexView *v, const char *what) {
    if (!v->L.size) {
        rt_log("vk tex: %s has no storage bytes", what);
        return NULL;
    }
    VkTex *t = make_tex(v, what);
    if (!t) return NULL;
    VkTexMatches overlaps = vk_tex_overlaps(&g_texs, t->gpu, t->size);
    for (VkTex *o; (o = vk_tex_next(&overlaps));)
        if (o->gpu_written && !g_aliases++)
            rt_log("vk tex: %s: a %s texture at %#llx overlaps a GPU-written %s one of another shape: its contents "
                   "come from memory, not from the GPU's drawing (first of these)",
                   what, vk_format_name(v->d.format), (unsigned long long)v->gpu, vk_format_name(o->d.format));
    vk_tex_insert(&g_texs, t->gpu, t->size, t);
    return t;
}

// ---- views
static VkImageViewType view_type(const char *type, const VkTex *t, int *ok) {
    *ok = 1;
    if (!type) return t->type == VK_IMAGE_TYPE_3D ? VK_IMAGE_VIEW_TYPE_3D : t->type == VK_IMAGE_TYPE_1D ? VK_IMAGE_VIEW_TYPE_1D
                                                                                                        : VK_IMAGE_VIEW_TYPE_2D;
    if (!strcmp(type, "target")) {   // a render target: a 3D texture's slices or a layered texture's layers
        if (t->type == VK_IMAGE_TYPE_1D) return t->layers > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        return t->type == VK_IMAGE_TYPE_3D || t->layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    }
    const char *p = type;
    if (*p == 'i' || *p == 'u') p++;
    p += !strncmp(p, "sampler", 7) ? 7 : !strncmp(p, "image", 5) ? 5 : 0;
    int array = strstr(p, "Array") != NULL;
    if (!strncmp(p, "Cube", 4)) {
        *ok = t->cube;
        return array ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
    }
    if (p[0] == '3') return *ok = t->type == VK_IMAGE_TYPE_3D, VK_IMAGE_VIEW_TYPE_3D;
    if (p[0] == '1') return *ok = t->type == VK_IMAGE_TYPE_1D, array ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
    *ok = t->type == VK_IMAGE_TYPE_2D;
    return array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
}

static VkComponentSwizzle swz(int nvn) { return nvn >= 0 && nvn <= 5 ? (VkComponentSwizzle)(nvn + 1) : VK_COMPONENT_SWIZZLE_IDENTITY; }

static int no_alpha(int nvn_format) {   // RGBX / BGRX / RGB5 / BGR5: alpha reads as one
    const char *n = vk_format_name(nvn_format);
    return !strncmp(n, "RGBX", 4) || !strncmp(n, "BGRX", 4) || !strcmp(n, "RGB5") || !strcmp(n, "BGR5");
}

static int make_view(IdEntry *e, const char *type, VkTexView *out, const char *what) {
    VkTex *t = e->tex;
    const NvnTexView *v = &e->desc;
    int ok, sub;
    VkImageViewType vt = view_type(type, t, &ok);
    VkFormat f = vk_format_image(v->format ? v->format : v->d.format, &sub);
    const VkFmt *fmt = vk_format(v->format ? v->format : v->d.format);
    if (!ok || f == VK_FORMAT_UNDEFINED || (fmt->bpb != vk_format(t->d.format)->bpb && !(t->aspect & VK_IMAGE_ASPECT_DEPTH_BIT))) {
        rt_log("vk tex: %s: view %s (%s) of a %s texture (target %d) cannot be made", what, type ? type : "target",
               vk_format_name(v->format), vk_format_name(t->d.format), t->d.target);
        return 0;
    }
    if (t->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) f = t->format;
    if (t->astc) f = fmt->flags & VKF_SRGB ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    int is_image = type && (!strncmp(type, "image", 5) || !strncmp(type, "uimage", 6) || !strncmp(type, "iimage", 6));
    int integer = (fmt->flags & VKF_INT) != 0;
    int shader_int = is_image && (type[0] == 'u' || (type[0] == 'i' && type[1] == 'i'));   // uimage, iimage
    if (is_image && shader_int != integer) {
        VkFormat twin = storage_twin(f, shader_int);
        if (twin) f = twin, integer = !integer;
        else
            vk_exec_once(type, "vk tex: a %s image binding reads a %s texture: no same-size format of the shader's "
                         "component type, its values are undefined (sm86/glsl/tex.py types images)", type,
                         vk_format_name(v->format ? v->format : v->d.format));
    }
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    ci.image = t->image, ci.viewType = vt, ci.format = f;
    uint32_t base_level = v->base_level < t->levels ? v->base_level : 0;
    uint32_t levels = v->num_levels ? v->num_levels : t->levels - base_level;
    int as_target = type && !strcmp(type, "target");
    // a 3D target's layers are its slices at the view's level (its depth there)
    uint32_t nlayers = as_target && t->type == VK_IMAGE_TYPE_3D ? (t->depth >> base_level ? t->depth >> base_level : 1)
                                                                : t->layers;
    uint32_t base_layer = t->type == VK_IMAGE_TYPE_3D && !as_target ? 0 : (v->min_layer < nlayers ? v->min_layer : 0);
    uint32_t layers = v->num_layers ? v->num_layers : nlayers - base_layer;
    if (base_level + levels > t->levels) levels = t->levels - base_level;
    if (base_layer + layers > nlayers) layers = nlayers - base_layer;
    if (!type) levels = 1, layers = 1;   // a copy: one level, one layer
    if (as_target) levels = 1;           // a render target: one level, the view's layers
    if (vt == VK_IMAGE_VIEW_TYPE_2D || vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_3D) layers = 1;
    if (vt == VK_IMAGE_VIEW_TYPE_CUBE) layers = 6;
    if (vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) layers -= layers % 6;
    VkImageAspectFlags aspect = t->aspect;
    if (aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) && type)
        aspect = v->ds_mode == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    if (type && strstr(type, "Shadow") && aspect != VK_IMAGE_ASPECT_DEPTH_BIT) {
        // Reject just this view type. The same texture may supply the shader's ordinary colour lookup.
        rt_log("vk tex: %s over %s %ux%u needs depth, binding zero depth for this view only",
               type, vk_format_name(t->d.format), t->w, t->h);
        return 0;
    }
    ci.subresourceRange = (VkImageSubresourceRange){aspect, base_level, levels, base_layer, layers};
    if (type && !strncmp(type + (type[0] == 'i' || type[0] == 'u'), "sampler", 7)) {
        ci.components = (VkComponentMapping){swz(v->swizzle[0]), swz(v->swizzle[1]), swz(v->swizzle[2]), swz(v->swizzle[3])};
        if (no_alpha(v->format)) {   // compose: a component that reads alpha reads one
            VkComponentSwizzle *c = &ci.components.r;
            for (int k = 0; k < 4; k++)
                if (c[k] == VK_COMPONENT_SWIZZLE_A || (k == 3 && c[k] == VK_COMPONENT_SWIZZLE_IDENTITY))
                    c[k] = VK_COMPONENT_SWIZZLE_ONE;
        }
    }
    VkImageViewUsageCreateInfo uci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
    int storage_ok;
    VkImageUsageFlags u = vk_format_usage(f, fmt, &storage_ok);
    // A view asks for what both its format and the image support (an image may be made for more: other formats' views).
    if (f != vk_format_image(v->format ? v->format : v->d.format, &sub)) u = vk_format_usage(f, vk_format(0), &storage_ok);
    uci.usage = u & t->usage;
    if (uci.usage) ci.pNext = &uci;
    if (vkCreateImageView(g_vk.dev, &ci, NULL, &out->view) != VK_SUCCESS) {
        rt_log("vk tex: %s: vkCreateImageView failed for %s", what, vk_format_name(v->format));
        return 0;
    }
    out->tex = t, out->image = t->image, out->format = f, out->aspect = aspect;
    out->components = ci.components, out->type = vt;
    out->width = t->w >> base_level ? t->w >> base_level : 1, out->height = t->h >> base_level ? t->h >> base_level : 1;
    out->layers = layers, out->base_level = base_level, out->levels = levels, out->base_layer = base_layer;
    out->image_3d = t->type == VK_IMAGE_TYPE_3D;
    out->copy_2d = !type && vt == VK_IMAGE_VIEW_TYPE_2D && t->samples == 1 ? uci.usage : 0;
    out->shadow_hd = t->d.width && t->w != t->d.width;
    out->samples = (uint8_t)t->samples, out->integer = (uint8_t)integer;
    out->depth = (t->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0, out->stencil = (t->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    return 1;
}

const VkTexView *vk_tex_view(uint32_t id, const char *type, const char *what) {
    plat_mutex_lock(&g_lock);
    IdEntry *e = id_entry(id, 0);
    if (e && !e->known) e = NULL;
    const VkTexView *r = NULL;
    if (!e) {
        plat_mutex_unlock(&g_lock);
        rt_log("vk tex: %s: texture view %u was never described", what, id);
        return NULL;
    }
    // One texture is read through views of several types (a lighting pass's 2D table that another shader declares as a
    // cube): a type that cannot be made gets the dummy of its type and leaves the others working. It used to fail the
    // whole texture, and the lighting read zeros for its environment table (docs/dev/symptoms.md, black metal).
    const char *key = type ? type : "";
    int i = 0;
    TexViews *views = e->views;
    while (views && i < views->count && strcmp(views->slots[i].type, key)) i++;
    if (e->tex) e->tex->used_frame = g_frame;
    if (views && i < views->count) {
        r = views->slots[i].bad ? NULL : &views->slots[i].v;
    } else if (!e->failed && (e->tex || vk_tex_gc_storage_live(e->desc.gpu, id, what))) {
        // doc: docs/dev/reference/vk-memory.md#textures-given-back
        // (no image for a storage whose pool the game finalized: a stale handle reads the dummy, not a new image that
        // nothing would ever give back)
        if (!e->tex) e->tex = find_storage(&e->desc);
        if (!e->tex) e->tex = new_storage(&e->desc, what);
        if (e->tex && e->tex->prefetched == 1) e->tex->prefetched = 2, g_pf_drawn++;   // made ahead: its first use
        if (!e->tex) {
            e->failed = 1;   // logged once by new_storage. Draws bind the dummy texture of their type.
        } else if (i == MAX_VIEWS) {
            rt_log("vk tex: %s: texture view %u is read through more than %d view types: the %s view is not made",
                   what, id, MAX_VIEWS, key);
        } else {
            if (!views) {
                views = calloc(1, sizeof *views);
                if (!views) rt_fatal("vk tex: out of host memory for views of texture %u", id);
                views->entry = e, views->next = e->tex->views;
                e->views = e->tex->views = views;
            }
            ViewSlot *v = &views->slots[views->count++];
            snprintf(v->type, sizeof v->type, "%s", key);
            v->bad = !make_view(e, type, &v->v, what);   // make_view logs why
            r = v->bad ? NULL : &v->v;
        }
    }
    plat_mutex_unlock(&g_lock);
    return r;
}

// ---- contents
uint64_t vk_tex_upload_total(void) { return __atomic_load_n(&g_upload_bytes, __ATOMIC_RELAXED); }   // the frame table's
void vk_tex_counts(uint64_t *images, uint64_t *bytes) {   // held now: made, less those given back (vk_tex_gc.c)
    *images = __atomic_load_n(&g_images, __ATOMIC_RELAXED), *bytes = __atomic_load_n(&g_bytes, __ATOMIC_RELAXED);
}

// doc: docs/dev/reference/vk-backend.md#textures
// Keep eight independent dependency chains for long inputs. Both the helper's snapshots and the replay
// thread use this in-memory checksum. Fold the lanes in order, then consume the last partial stripe.
static inline uint64_t mix_word(uint64_t h, uint64_t word) {
    h = (h ^ word) * 0xff51afd7ed558ccdull;
    return h ^ (h >> 32);
}

uint64_t vk_hash64(const uint8_t *p, uint64_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    uint64_t i = 0;
    if (n >= 64) {
        uint64_t lane[8] = {h, h + 1, h + 2, h + 3, h + 4, h + 5, h + 6, h + 7};
        for (; i + 64 <= n; i += 64) {
            uint64_t words[8];
            memcpy(words, p + i, sizeof words);
            for (int j = 0; j < 8; j++) lane[j] = mix_word(lane[j], words[j]);
        }
        for (int j = 0; j < 8; j++) h = mix_word(h, lane[j]);
    }
    for (; i + 8 <= n; i += 8) {
        uint64_t word;
        memcpy(&word, p + i, sizeof word);
        h = mix_word(h, word);
    }
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

uint32_t vk_tex_hash_chunks(const uint8_t *mem, uint64_t n, uint64_t *out) {   // any thread
    uint32_t chunks = (uint32_t)((n + CHUNK - 1) / CHUNK);
    for (uint32_t c = 0; c < chunks; c++) {
        uint64_t lo = (uint64_t)c * CHUNK;
        out[c] = vk_hash64(mem + lo, n - lo < CHUNK ? n - lo : CHUNK);
    }
    return chunks;
}

// Hashes the storage's chunks; returns 1 when one changed (dirty range widened).
static int hash_source(VkTex *t, const uint8_t *mem, uint64_t avail) {
    uint64_t t0 = plat_now_ns();
    if (!mem) {
        t->write_stamp = 0;
        return 0;
    }
    uint64_t n = t->size < avail ? t->size : avail;
    if (n < CHUNK || n != t->size || (uintptr_t)mem != t->gpu) {
        t->write_stamp = 0;
    } else if (vk_pool_texture_clean(mem, n, t->pool_serial, &t->write_stamp)) {
        g_clean_bytes += n;
        g_clean_ns += plat_now_ns() - t0;
        return 0;
    }
    uint32_t chunks = (uint32_t)((n + CHUNK - 1) / CHUNK);
    if (!t->chunk_hash) t->chunk_hash = calloc(chunks ? chunks : 1, 8), t->nchunks = chunks;
    int changed = 0;
    for (uint32_t c = 0; c < t->nchunks && c < chunks; c++) {
        uint64_t lo = (uint64_t)c * CHUNK, len = n - lo < CHUNK ? n - lo : CHUNK;
        uint64_t h = vk_hash64(mem + lo, len);
        if (h != t->chunk_hash[c]) {
            if (!changed || lo < t->dirty_lo) t->dirty_lo = lo;
            if (lo + len > t->dirty_hi) t->dirty_hi = lo + len;
            t->chunk_hash[c] = h, changed = 1;
        }
    }
    g_hashed_bytes += n, g_hash_ns += plat_now_ns() - t0;
    return changed;
}

static int rehash(VkTex *t) {
    VkTexSource source = vk_tex_source(t->gpu, t->size, 0);
    int changed = hash_source(t, source.data, source.size);
    free(source.owned);
    return changed;
}

static int stale(VkTex *t);
int vk_tex_stale(VkTex *t) {   // doc: docs/dev/reference/vk-backend.md#textures
    if (t->prefetched != 2) return stale(t);
    // An image made ahead, at its first use: memory that changed since it was read is read again now, as a first
    // use without the option would have read it (doc: docs/dev/reference/vk-formats.md#prepared-ahead).
    t->prefetched = 3;
    int r = stale(t);
    if (r) g_pf_changed++;
    return r;
}

static int stale(VkTex *t) {
    if (t->fresh) return 1;
    if (t->wait_seq) {
        if (t->wait_seq >= g_recording) {   // written by this job: its draws see the old contents, the next job the new
            if (!g_gpu_late++) rt_log("vk tex: a texture at %#llx is used in the job whose buffer copy fills it: the "
                                      "new contents from the next job on (first of these)", (unsigned long long)t->gpu);
            return 0;
        }
        if (vk_sync_completed() < t->wait_seq) vk_sync_wait(t->wait_seq, ~0ull);
        t->wait_seq = 0, g_gpu_refreshes++;
        return 1;
    }
    if (t->gpu_written || !t->cpu_visible || t->skip_upload || t->checked_frame == g_frame) return t->dirty_hi > t->dirty_lo;
    t->checked_frame = g_frame;
    if (rehash(t)) g_reuploads++;
    return t->dirty_hi > t->dirty_lo;
}

static void barrier_all(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 1, &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

static void image_to_general(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier2 ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    ib.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    ib.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    // the whole image: VK_REMAINING_ARRAY_LAYERS, not 1, for a 3D image (with maintenance9 a layer is one slice)
    ib.image = image, ib.subresourceRange = (VkImageSubresourceRange){aspect, 0, VK_REMAINING_MIP_LEVELS, 0,
                                                                      VK_REMAINING_ARRAY_LAYERS};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 0, NULL, 0, NULL, 1, &ib};
    vkCmdPipelineBarrier2(cb, &di);
}

// A Vulkan blit takes images and interprets their creation formats. Preserve the NVN view's interpretation when
// the same storage has already been used in a different format. The caller copies just the affected region.
// doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
VkImage vk_tex_blit_image(VkCommandBuffer cb, const VkTexView *v) {
    VkTex *t = v->tex;
    if (t->format == v->format) return t->image;
    for (BlitImage *b = t->blit_images; b; b = b->next)
        if (b->format == v->format) return b->image;
    BlitImage *b = calloc(1, sizeof *b);
    if (!b) rt_fatal("vk tex: out of host memory for a blit image");
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = t->type, ci.format = v->format, ci.extent = (VkExtent3D){t->w, t->h, t->depth};
    ci.mipLevels = t->levels, ci.arrayLayers = t->layers, ci.samples = (VkSampleCountFlagBits)t->samples;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VK_CHECK(vkCreateImage(g_vk.dev, &ci, NULL, &b->image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(g_vk.dev, b->image, &req);
    if (!vk_mem_alloc(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &b->allocation, "formatted blit"))
        rt_fatal("vk tex: out of GPU memory for a %ux%u blit image (format %d)", t->w, t->h, v->format);
    VK_CHECK(vkBindImageMemory(g_vk.dev, b->image, b->allocation.mem, b->allocation.off));
    image_to_general(cb, b->image, t->aspect);
    b->format = v->format, b->next = t->blit_images, t->blit_images = b;
    return b->image;
}

VkImage vk_tex_blit_source(VkCommandBuffer cb, const VkTexView *v, VkImageSubresourceLayers layers,
                           VkOffset3D at, VkExtent3D extent) {
    VkImage image = vk_tex_blit_image(cb, v);
    if (image != v->image) {
        VkImageCopy c = {layers, at, layers, at, extent};
        vkCmdCopyImage(cb, v->image, VK_IMAGE_LAYOUT_GENERAL, image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        barrier_all(cb);
    }
    return image;
}

static void clear_new(VkCommandBuffer cb, VkTex *t) {   // contents not read from memory start as zeros
    VkImageSubresourceRange r = {t->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (t->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) {
        VkClearDepthStencilValue z = {0, 0};
        vkCmdClearDepthStencilImage(cb, t->image, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &r);
    } else {
        VkClearColorValue c = {{0}};
        vkCmdClearColorImage(cb, t->image, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &r);
    }
}

// One level's size: texels, blocks, its bytes in memory order (n) and the bytes its image takes (out: RGBA8 texels
// for decoded ASTC, else the blocks).
typedef struct { uint32_t lw, lh, ld, bw, bh; uint64_t row, img, n, slice, out; } LevelSize;
static void level_size(const VkTex *t, uint32_t level, LevelSize *g) {
    const VkFmt *f = vk_format(t->d.format);
    g->lw = t->w >> level ? t->w >> level : 1, g->lh = t->h >> level ? t->h >> level : 1;
    g->ld = t->depth >> level ? t->depth >> level : 1;
    g->bw = (g->lw + f->bw - 1) / f->bw, g->bh = (g->lh + f->bh - 1) / f->bh;
    g->row = (uint64_t)g->bw * f->bpb, g->img = g->row * g->bh, g->n = g->img * g->ld;
    g->slice = (uint64_t)g->lw * g->lh * 4;
    g->out = t->astc ? g->slice * g->ld : g->n;
}

// One level of one layer (all depth slices) from memory into dst: block-linear unswizzled, or pitch rows copied.
static void level_blocks(const VkTex *t, const LevelSize *g, uint32_t level, uint32_t layer, const uint8_t *mem,
                         uint64_t avail, uint8_t *dst) {
    if (t->L.linear) {   // pitch rows: the given stride, level 0 only (NVN has no mipmapped linear textures)
        uint64_t stride = t->d.stride ? t->d.stride : ((g->row + t->L.align - 1) & ~(uint64_t)(t->L.align - 1));
        uint64_t base = (uint64_t)layer * t->L.layer_size;
        for (uint32_t y = 0; y < g->bh; y++) {
            uint64_t at = base + y * stride;
            if (at + g->row <= avail) memcpy(dst + y * g->row, mem + at, g->row);
            else memset(dst + y * g->row, 0, g->row);
        }
    } else {
        unsigned th, td;
        nvn_layout_level_tiles(&t->d, level, &th, &td);
        uint64_t at = (uint64_t)layer * t->L.layer_size + nvn_layout_level_offset(&t->d, level);
        VkSwz s = {g->bw, g->bh, g->ld, vk_format(t->d.format)->bpb, th, td, g_x1};
        vk_swz_unpack(&s, at < avail ? mem + at : mem, at < avail ? avail - at : 0, dst, g->row, g->img);
    }
}

static void copy_level(VkCommandBuffer cb, VkTex *t, const LevelSize *g, uint32_t level, uint32_t layer, VkBuffer buf,
                       VkDeviceSize off) {
    VkBufferImageCopy r = {off, 0, 0, {t->aspect, level, layer, 1}, {0, 0, 0}, {g->lw, g->lh, g->ld}};
    vkCmdCopyBufferToImage(cb, buf, t->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    g_upload_bytes += g->n;
}

// One level of one layer (all depth slices) unswizzled into the arena, copied to the image.
static void upload_level(VkCommandBuffer cb, VkTex *t, VkArena *ar, uint32_t level, uint32_t layer, const uint8_t *mem,
                         uint64_t avail) {
    const VkFmt *f = vk_format(t->d.format);
    LevelSize g;
    level_size(t, level, &g);
    VkBuffer buf;
    VkDeviceSize off;
    uint8_t *dst = vk_arena_get(ar, g.n, 16, &buf, &off);
    level_blocks(t, &g, level, layer, mem, avail, dst);
    if (t->astc) {   // the blocks decoded: RGBA8 texels, rows packed
        VkBuffer dbuf;
        VkDeviceSize doff;
        uint8_t *rgba = vk_arena_get(ar, g.out, 16, &dbuf, &doff);
        uint64_t t0 = plat_now_ns();
        for (uint32_t z = 0; z < g.ld; z++)
            vk_astc_decode_upload(dst + z * g.img, g.lw, g.lh, f->bw, f->bh, (f->flags & VKF_SRGB) != 0, rgba + z * g.slice);
        g_astc_ns += plat_now_ns() - t0, g_astc_texels += (uint64_t)g.lw * g.lh * g.ld;
        buf = dbuf, off = doff;
    }
    copy_level(cb, t, &g, level, layer, buf, off);
}

// ---- contents prepared ahead (vk_tex_prefetch.c) doc: docs/dev/reference/vk-formats.md#prepared-ahead
uint64_t vk_tex_contents_size(const NvnTexView *v) {
    VkTex t = {0};
    shape(&t, v);
    t.astc = vk_tex_astc_decoded(v->d.format);
    uint64_t n = 0;
    for (uint32_t level = 0; level < t.levels; level++) {
        LevelSize g;
        level_size(&t, level, &g);
        n += g.out;
    }
    return n * t.layers;
}

// What vk_tex_prepare uploads, made on the calling thread into out (every layer's levels in order): the serial ASTC
// decoder over strips of whole block rows, as vk_astc_workers.c splits a level (the same bytes: gfx-vk-astc-upload).
// stop(ctx) is asked between strips; 0 when it said stop.
int vk_tex_contents(const NvnTexView *v, const uint8_t *mem, uint64_t avail, uint8_t *out, int (*stop)(void *),
                    void *ctx) {
    VkTex t = {0};
    shape(&t, v);
    t.astc = vk_tex_astc_decoded(v->d.format);
    if (avail > t.size) avail = t.size;
    const VkFmt *f = vk_format(t.d.format);
    uint64_t most = 0;   // the largest level's blocks: where ASTC levels are unswizzled before decoding
    for (uint32_t level = 0; level < t.levels; level++) {
        LevelSize g;
        level_size(&t, level, &g);
        most = g.n > most ? g.n : most;
    }
    uint8_t *blocks = t.astc ? malloc(most ? most : 1) : NULL;
    if (t.astc && !blocks) return 0;
    for (uint32_t layer = 0; layer < t.layers; layer++)
        for (uint32_t level = 0; level < t.levels; level++) {
            LevelSize g;
            level_size(&t, level, &g);
            if (!t.astc) {
                level_blocks(&t, &g, level, layer, mem, avail, out);
                out += g.out;
                if (stop && stop(ctx)) return 0;
                continue;
            }
            level_blocks(&t, &g, level, layer, mem, avail, blocks);
            uint32_t rows = ASTC_STRIP_BLOCKS / g.bw ? ASTC_STRIP_BLOCKS / g.bw : 1;   // block rows a strip
            for (uint32_t z = 0; z < g.ld; z++)
                for (uint32_t r0 = 0; r0 < g.bh; r0 += rows) {
                    uint32_t n = g.bh - r0 < rows ? g.bh - r0 : rows, y0 = r0 * f->bh;
                    uint32_t h = g.lh - y0 < n * f->bh ? g.lh - y0 : n * f->bh;
                    astc_decode_ldr(blocks + z * g.img + r0 * g.row, g.lw, h, f->bw, f->bh, (f->flags & VKF_SRGB) != 0,
                                    out + z * g.slice + (uint64_t)y0 * g.lw * 4);
                    if (stop && stop(ctx)) return free(blocks), 0;
                }
            out += g.out;
        }
    free(blocks);
    return 1;
}

// Every level of every layer from prepared contents (vk_tex_contents' bytes) through the arena into the image.
static void upload_contents(VkCommandBuffer cb, VkTex *t, VkArena *ar, const uint8_t *bytes) {
    for (uint32_t layer = 0; layer < t->layers; layer++)
        for (uint32_t level = 0; level < t->levels; level++) {
            LevelSize g;
            level_size(t, level, &g);
            VkBuffer buf;
            VkDeviceSize off;
            memcpy(vk_arena_get(ar, g.out, 16, &buf, &off), bytes, g.out);
            bytes += g.out;
            copy_level(cb, t, &g, level, layer, buf, off);
        }
    g_uploads++;
}

// Only formats where the clear produces the exact zero bit pattern in every stored component.
// doc: docs/dev/reference/vk-formats.md#virtual-textures
static int can_clear_zero(const VkTex *t) {
    if (!t->fresh || t->cpu_visible || t->size < NVN_SPARSE_PAGE || t->astc ||
        !(t->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return 0;
    switch (t->format) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return 1;
    default: return 0;
    }
}

// The caller proved full XY coverage and all channels. A transfer view describes one layer even
// for a multi-layer clear, so compare the command's layer count with the backing image.
// doc: docs/dev/reference/vk-backend.md#transfers-reports-and-events
int vk_tex_first_clear(VkCommandBuffer cb, const VkTexView *v, uint32_t layers) {
    VkTex *t = v->tex;
    if (!t->fresh || t->gpu_written || t->skip_upload || t->wait_seq || t->astc ||
        t->type != VK_IMAGE_TYPE_2D || t->aspect != VK_IMAGE_ASPECT_COLOR_BIT ||
        t->format != v->format || !(t->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        v->base_level || v->base_layer || t->levels != 1 || layers != t->layers ||
        v->width != t->w || v->height != t->h) return 0;
    image_to_general(cb, t->image, t->aspect);
    t->fresh = 0;
    g_first_clears++, g_first_bytes += t->size;
    return 1;
}

static int from_prefetch(VkCommandBuffer cb, VkTex *t, VkArena *ar);
void vk_tex_prepare(VkCommandBuffer cb, VkTex *t, VkArena *ar) {
    if (t->fresh) image_to_general(cb, t->image, t->aspect);
    if (t->skip_upload || t->gpu_written) {
        if (t->fresh) clear_new(cb, t);
        t->fresh = 0, t->dirty_lo = t->dirty_hi = 0;
        barrier_all(cb);
        return;
    }
    VkTexSource source = vk_tex_source(t->gpu, t->size, can_clear_zero(t));
    const uint8_t *mem = source.data;
    uint64_t avail = source.size;
    if (source.zero) {
        clear_new(cb, t);
        g_zero_images++, g_zero_bytes += avail;
    } else if (!mem) {
        rt_log("vk tex: texture at %#llx is in no memory pool: it starts as zeros", (unsigned long long)t->gpu);
        clear_new(cb, t);
    } else {
        if (source.owned) g_gathered++, g_gathered_bytes += avail;
        if (t->cpu_visible && !t->chunk_hash) hash_source(t, mem, avail);
        if (!(t->fresh && !t->prefetched && from_prefetch(cb, t, ar))) {
            for (uint32_t layer = 0; layer < t->layers; layer++)
                for (uint32_t level = 0; level < t->levels; level++) upload_level(cb, t, ar, level, layer, mem, avail);
            g_uploads++;
        }
    }
    free(source.owned);
    t->fresh = 0, t->dirty_lo = t->dirty_hi = 0;
    barrier_all(cb);
}

// doc: docs/dev/reference/vk-formats.md#prepared-ahead
// A first use: the contents a helper prepared for this storage, taken when the memory they came from is the memory now
// (a CPU-visible pool: the same chunk hashes; a pool the CPU cannot write: no GPU write since, vk_tex_prefetch.c).
static int from_prefetch(VkCommandBuffer cb, VkTex *t, VkArena *ar) {
    const uint64_t *hash;
    uint32_t nchunks;
    void *h;
    const uint8_t *c = vk_tex_prefetch_take(t->gpu, &t->d, &t->L, &hash, &nchunks, &h);
    if (!c) return 0;
    int same = !t->cpu_visible ||
               (hash && t->chunk_hash && nchunks == t->nchunks && !memcmp(hash, t->chunk_hash, (size_t)nchunks * 8));
    if (same) upload_contents(cb, t, ar, c);
    vk_tex_prefetch_release(h, same);
    return same;
}

// The image of v's storage made now, before any use, and filled from contents (vk_tex_contents' bytes; hash: the
// chunk hashes of the memory they came from, kept as a first use's would be). 1 made, 0 the storage has an image
// already, -1 it cannot be made (logged by make_tex). *bytes: the source bytes uploaded (as upload_mib counts them).
int vk_tex_adopt(VkCommandBuffer cb, VkArena *ar, const NvnTexView *v, const uint8_t *contents, const uint64_t *hash,
                 uint32_t nchunks, uint64_t *bytes) {
    *bytes = 0;
    plat_mutex_lock(&g_lock);
    if (find_storage(v)) {
        plat_mutex_unlock(&g_lock);
        return 0;
    }
    VkTex *t = new_storage(v, "a texture prepared ahead");
    if (t) t->prefetched = 1;
    plat_mutex_unlock(&g_lock);
    if (!t) return -1;
    uint64_t before = g_upload_bytes;
    image_to_general(cb, t->image, t->aspect);
    upload_contents(cb, t, ar, contents);   // compressed colour only (vk_tex_prefetch.c eligible): never skip_upload
    if (t->cpu_visible && hash && nchunks && (t->chunk_hash = malloc((size_t)nchunks * 8)))
        memcpy(t->chunk_hash, hash, (size_t)nchunks * 8), t->nchunks = nchunks;
    t->fresh = 0, t->dirty_lo = t->dirty_hi = 0;
    barrier_all(cb);
    *bytes = g_upload_bytes - before;
    return 1;
}

// A GPU write into memory of images made ahead and not used yet, through a binding or an update the buffer-copy check
// does not see: they are read again once the write completed, as their first use would have read the memory then.
void vk_tex_mark_undrawn(uint64_t gpu, uint64_t size, uint64_t seq) {
    plat_mutex_lock(&g_lock);
    VkTexMatches matches = vk_tex_overlaps(&g_texs, gpu, size);
    for (VkTex *t; (t = vk_tex_next(&matches));)
        if (t->prefetched == 1)
            t->dirty_lo = 0, t->dirty_hi = t->size, t->wait_seq = seq > t->wait_seq ? seq : t->wait_seq;
    plat_mutex_unlock(&g_lock);
}

void vk_tex_prefetched_counts(uint64_t *drawn, uint64_t *changed, uint64_t *never_drawn) {
    plat_mutex_lock(&g_lock);
    uint64_t live = 0;
    for (size_t i = 0; i < g_texs.count; i++) live += g_texs.ranges[i].tex->prefetched == 1;
    *drawn = g_pf_drawn, *changed = g_pf_changed, *never_drawn = __atomic_load_n(&g_pf_never, __ATOMIC_RELAXED) + live;
    plat_mutex_unlock(&g_lock);
}

void vk_tex_written(VkTex *t) {
    if (t) t->gpu_written = 1, t->dirty_lo = t->dirty_hi = 0;
}

int vk_tex_is_written(const VkTex *t) { return t && t->gpu_written; }

// doc: docs/dev/reference/frame-pipeline.md#light-replay
LightTarget *vk_tex_light(VkTex *t) { return t ? &t->light : NULL; }
void vk_tex_mark_presented(VkTex *t) {
    if (t) t->light.shown = 1;
}

void vk_tex_frame(uint64_t seq) { g_frame++, g_recording = seq; }   // replay thread, at each job's recording

void vk_tex_host_write(uint64_t gpu, uint64_t size) { vk_tex_buffer_written(gpu, size, 0); }

// doc: docs/dev/reference/vk-backend.md#texture-addresses
// A host write (sequence zero) can extend an existing dirty range without cancelling an outstanding GPU wait.
void vk_tex_buffer_written(uint64_t gpu, uint64_t size, uint64_t seq) {
    plat_mutex_lock(&g_lock);
    VkTexMatches matches = vk_tex_overlaps(&g_texs, gpu, size);
    for (VkTex *t; (t = vk_tex_next(&matches));)
        if (!t->gpu_written && !t->skip_upload) {
            uint64_t lo = gpu > t->gpu ? gpu - t->gpu : 0, hi = gpu + size - t->gpu < t->size ? gpu + size - t->gpu : t->size;
            if (t->dirty_hi <= t->dirty_lo) t->dirty_lo = lo, t->dirty_hi = hi;
            else t->dirty_lo = lo < t->dirty_lo ? lo : t->dirty_lo, t->dirty_hi = hi > t->dirty_hi ? hi : t->dirty_hi;
            if (seq > t->wait_seq) t->wait_seq = seq;
        }
    plat_mutex_unlock(&g_lock);
}

void vk_tex_explain(const VkTex *t, char *out, size_t n) {
    snprintf(out, n, "storage %#llx+%#llx, pool flags %#x, %s, %s, last checked at submission %llu of %llu",
             (unsigned long long)t->gpu, (unsigned long long)t->size, vk_pool_flags(t->gpu),
             t->gpu_written ? "GPU-written (memory no longer read)" : "never GPU-written",
             t->skip_upload ? "not uploaded (depth/multisample/no bytes)" : t->cpu_visible ? "CPU-visible pool"
                                                                                           : "CPU-invisible pool",
             (unsigned long long)t->checked_frame, (unsigned long long)g_frame);
}

// ---- Missing or incompatible bindings. A comparison instruction requires a depth view even when
// the shader takes the branch that reads the colour view instead (VUID-vkCmdDrawIndexed-None-06479).
// doc: docs/dev/reference/vk-backend.md#samplers
static struct {
    VkTex images[VK_IMAGE_TYPE_3D + 1];
    VkTexView views[VK_IMAGE_VIEW_TYPE_CUBE_ARRAY + 1];
} g_dummy[2];   // colour / depth, indexed by the Vulkan image and view types

static void dummy_image(VkTex *t, VkImageType dim, int shadow) {
    t->type = dim;
    t->cube = dim == VK_IMAGE_TYPE_2D;
    t->layers = t->cube ? 6 : 1;
    t->levels = 1;
    t->aspect = shadow ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    t->format = shadow ? VK_FORMAT_D16_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, t->cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
                            dim, t->format, {1, 1, 1}, 1, t->layers, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    if (!shadow) ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    VK_CHECK(vkCreateImage(g_vk.dev, &ci, NULL, &t->image));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(g_vk.dev, t->image, &r);
    if (!vk_mem_alloc(&r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &t->a, "dummy texture")) rt_fatal("vk: no memory");
    VK_CHECK(vkBindImageMemory(g_vk.dev, t->image, t->a.mem, t->a.off));
    VkCommandBuffer cb = vk_sync_one_shot_begin();
    image_to_general(cb, t->image, t->aspect);
    clear_new(cb, t);
    vk_sync_one_shot_end(cb);
}

const VkTexView *vk_tex_dummy(const char *type) {
    int shadow = strstr(type, "Shadow") != NULL, ok;
    VkTex probe = {.type = VK_IMAGE_TYPE_2D, .cube = 1};
    VkImageViewType vt = view_type(type, &probe, &ok);
    VkTexView *v = &g_dummy[shadow].views[vt];
    if (v->view) return v;
    VkImageType dim = vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? VK_IMAGE_TYPE_1D :
                      vt == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    VkTex *t = &g_dummy[shadow].images[dim];
    if (!t->image) dummy_image(t, dim, shadow);
    uint32_t layers = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? 6 : 1;
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, t->image, vt, t->format};
    ci.subresourceRange = (VkImageSubresourceRange){t->aspect, 0, 1, 0, layers};
    VK_CHECK(vkCreateImageView(g_vk.dev, &ci, NULL, &v->view));
    v->image = t->image, v->format = t->format, v->aspect = t->aspect, v->depth = shadow;
    v->width = v->height = v->levels = v->samples = 1, v->layers = layers;
    return v;
}

// ---- ReadTexels / WriteTexels: one-shot copies on the replay thread, after everything submitted before them
typedef struct { const GfxTexels *t; int write; } TexelJob;

static void texels_run(void *ctx) {
    TexelJob *j = ctx;
    if (j->write && vk_view_observing()) vk_view_refuse(VIEW_TRANSFER);
    const GfxTexels *x = j->t;
    const VkTexView *v = vk_tex_view(x->texview, NULL, j->write ? "WriteTexels" : "ReadTexels");
    const NvnTexView *d = gfx_texview(x->texview);
    if (!v || !d) return;
    const VkFmt *f = vk_format(d->format);
    uint32_t w = x->region[3] > 0 ? (uint32_t)x->region[3] : 1, h = x->region[4] > 0 ? (uint32_t)x->region[4] : 1;
    uint32_t dz = x->region[5] > 0 ? (uint32_t)x->region[5] : 1;
    uint32_t bw = (w + f->bw - 1) / f->bw, bh = (h + f->bh - 1) / f->bh;
    uint64_t row = (uint64_t)bw * f->bpb, img = row * bh;
    uint64_t srow = x->row_stride ? x->row_stride : row, simg = x->image_stride ? x->image_stride : srow * bh;
    VkBuf st;
    if (!vk_buf_make(&st, img * dz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "texels"))
        rt_fatal("vk: no host-visible memory for %llu bytes of texels", (unsigned long long)(img * dz));
    int is3d = v->tex->type == VK_IMAGE_TYPE_3D;
    VkBufferImageCopy r = {0, 0, 0, {v->aspect & VK_IMAGE_ASPECT_STENCIL_BIT && !(v->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_STENCIL_BIT : (v->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : v->aspect), v->base_level, is3d ? 0 : v->base_layer + (uint32_t)x->region[2], is3d ? 1 : dz},
                           {x->region[0], x->region[1], is3d ? x->region[2] : 0}, {w, h, is3d ? dz : 1}};
    VkCommandBuffer cb = vk_sync_one_shot_begin();
    VkArena ar = {0};
    if (v->tex->fresh || vk_tex_stale(v->tex)) vk_tex_prepare(cb, v->tex, &ar);
    if (j->write) {
        for (uint32_t z = 0; z < dz; z++)
            for (uint32_t y = 0; y < bh; y++) memcpy((uint8_t *)st.a.map + z * img + y * row, x->host + z * simg + y * srow, row);
        vkCmdCopyBufferToImage(cb, st.buf, v->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        vk_tex_written(v->tex);
    } else {
        vkCmdCopyImageToBuffer(cb, v->image, VK_IMAGE_LAYOUT_GENERAL, st.buf, 1, &r);
    }
    barrier_all(cb);
    vk_sync_one_shot_end(cb);
    vk_arena_free(&ar);
    if (!j->write)
        for (uint32_t z = 0; z < dz; z++)
            for (uint32_t y = 0; y < bh; y++) memcpy(x->host + z * simg + y * srow, (uint8_t *)st.a.map + z * img + y * row, row);
    vk_buf_free(&st);
}

void vk_tex_read_texels(const GfxTexels *t) {
    TexelJob j = {t, 0};
    vk_sync_on_replay(texels_run, &j);
}

void vk_tex_write_texels(const GfxTexels *t) {
    TexelJob j = {t, 1};
    vk_sync_on_replay(texels_run, &j);
}

// The account's parts of the "texture" rows: what kind of image holds the bytes, measured at each report. A texture
// is in one class: its storage's pool is gone (the game finalized it: with tex-release 1 the image is given back
// within a few jobs; with 0 it stays to the end of the run), else decoded ASTC, else GPU-written (targets, storage, copy
// destinations), else sampled from a CPU-visible or a CPU-invisible pool. And, across the classes, the bytes of images
// no job looked up for IDLE_JOBS jobs. doc: docs/dev/reference/memory-budget.md#gpu-memory
enum { IDLE_JOBS = 1800 };   // about 10 s at 3 jobs a frame
static uint32_t g_reported_heaps;
static void account_probe(void) {
    enum { DEAD, ASTC, WRITTEN, VISIBLE, INVISIBLE, IDLE, NCLASS };
    static const char *const NAME[NCLASS] = {
        "storage's pool finalized by the game", "ASTC decoded to RGBA8", "GPU-written (targets, storage images)",
        "sampled, from a CPU-visible pool", "sampled, from a CPU-invisible pool", "(any class) not used for 1800 jobs",
    };
    uint64_t sum[VK_MAX_MEMORY_HEAPS][NCLASS] = {{0}};
    plat_mutex_lock(&g_lock);
    for (size_t i = 0; i < g_texs.count; i++) {
        const VkTex *t = g_texs.ranges[i].tex;
        uint32_t h = g_vk.memp.memoryTypes[t->a.type].heapIndex;
        int c = t->pool_serial != vk_pool_serial(t->gpu) ? DEAD : t->astc ? ASTC : t->gpu_written || t->skip_upload ? WRITTEN
              : t->cpu_visible ? VISIBLE : INVISIBLE;
        sum[h][c] += t->a.size, g_reported_heaps |= 1u << h;
        if (g_frame - t->used_frame > IDLE_JOBS) sum[h][IDLE] += t->a.size;
    }
    plat_mutex_unlock(&g_lock);
    for (int h = 0; h < MA_HEAPS; h++)
        if (g_reported_heaps & (1u << h))
            for (int c = 0; c < NCLASS; c++) ma_set(ma_row(h, NAME[c], "texture"), sum[h][c], 0);
}

void vk_tex_account_start(void) { g_reported_heaps = 0; ma_probe(account_probe); }

void vk_tex_stats_log(void) {
    if (g_first_clears)
        rt_log("vk tex: %llu full first clears replaced %.1f MiB of initial storage reads",
               (unsigned long long)g_first_clears, g_first_bytes / 1048576.0);
    if (g_zero_images || g_gathered)
        rt_log("vk tex: %llu verified zero images (%.1f MiB of storage), %llu virtual sources gathered (%.1f MiB)",
               (unsigned long long)g_zero_images, g_zero_bytes / 1048576.0,
               (unsigned long long)g_gathered, g_gathered_bytes / 1048576.0);
    if (g_clean_bytes)
        rt_log("vk tex: write tracking avoided hashing %.1f MiB in %.1f ms of page checks",
               g_clean_bytes / 1048576.0, g_clean_ns / 1e6);
    rt_log("vk tex: %llu images made, %llu held (%.1f MiB), %llu uploads (%.1f MiB), %llu re-uploads after CPU writes; "
           "hashed %.1f MiB in %.1f ms for CPU-write checks; %llu aliases of GPU-written textures",
           (unsigned long long)g_made, (unsigned long long)g_images, g_bytes / 1048576.0, (unsigned long long)g_uploads,
           g_upload_bytes / 1048576.0,
           (unsigned long long)g_reuploads, g_hashed_bytes / 1048576.0, g_hash_ns / 1e6, (unsigned long long)g_aliases);
    if (g_gpu_refreshes || g_gpu_late)
        rt_log("vk tex: %llu textures read again after a GPU buffer write into their storage (%llu used in that job)",
               (unsigned long long)g_gpu_refreshes, (unsigned long long)g_gpu_late);
    if (g_astc_texels)
        rt_log("vk tex: ASTC decoded on the CPU (this GPU cannot sample it): %.1f M texels in %.1f ms",
               g_astc_texels / 1e6, g_astc_ns / 1e6);
}

// ---- giving images back (when: vk_tex_gc.c) doc: docs/dev/reference/vk-memory.md#textures-given-back
static void free_tex(VkTex *t) {   // not reachable from the tables any more; the GPU no longer uses it
    while (t->views) {
        TexViews *v = t->views;
        t->views = v->next;
        for (int k = 0; k < v->count; k++)
            if (!v->slots[k].bad) vkDestroyImageView(g_vk.dev, v->slots[k].v.view, NULL);
        free(v);
    }
    while (t->blit_images) {
        BlitImage *b = t->blit_images;
        t->blit_images = b->next;
        vkDestroyImage(g_vk.dev, b->image, NULL);
        vk_mem_free(&b->allocation);
        free(b);
    }
    __atomic_sub_fetch(&g_images, 1, __ATOMIC_RELAXED), __atomic_sub_fetch(&g_bytes, t->a.size, __ATOMIC_RELAXED);
    if (t->prefetched == 1) __atomic_add_fetch(&g_pf_never, 1, __ATOMIC_RELAXED);   // made ahead, never used
    vkDestroyImage(g_vk.dev, t->image, NULL);
    vk_mem_free(&t->a);
    free(t->chunk_hash);
    free(t);
}

VkTex *vk_tex_detach(uint64_t gpu, uint64_t size, int overlaps, uint32_t *n, uint64_t *bytes) {
    VkTex *out = NULL;
    plat_mutex_lock(&g_lock);
    for (size_t i = vk_tex_lower(&g_texs, gpu); i < g_texs.count;) {
        VkTex *t = g_texs.ranges[i].tex;
        if (t->gpu - gpu >= size) break;
        if (overlaps && vk_tex_gc_storage_live(t->gpu, 0, NULL)) {
            i++;
            continue;
        }
        vk_tex_remove(&g_texs, i);
        if (vk_scene_on) vk_scene_retired(t->image);
        for (TexViews *v = t->views; v; v = v->next) v->entry->views = NULL, v->entry->tex = NULL;
        t->next = out, out = t;
        (*n)++, *bytes += t->a.size;
    }
    plat_mutex_unlock(&g_lock);
    return out;
}

void vk_tex_free(VkTex *list) {
    while (list) {
        VkTex *t = list;
        list = t->next;
        free_tex(t);
    }
}

void vk_tex_destroy(void) {
    vk_astc_workers_stop();
    for (size_t i = 0; i < g_texs.count; i++) free_tex(g_texs.ranges[i].tex);
    free(g_texs.ranges);
    g_texs = (VkTexIndex){0};
    for (uint32_t p = 0; p < g_npages; p++) free(g_pages[p]);
    free(g_pages);
    g_pages = NULL, g_npages = 0;
    for (int s = 0; s < 2; s++) {
        for (int i = 0; i <= VK_IMAGE_VIEW_TYPE_CUBE_ARRAY; i++)
            if (g_dummy[s].views[i].view) vkDestroyImageView(g_vk.dev, g_dummy[s].views[i].view, NULL);
        for (int i = 0; i <= VK_IMAGE_TYPE_3D; i++) {
            VkTex *t = &g_dummy[s].images[i];
            if (t->image) vkDestroyImage(g_vk.dev, t->image, NULL), vk_mem_free(&t->a);
        }
    }
    memset(&g_dummy, 0, sizeof g_dummy);
    g_made = 0, g_pf_drawn = g_pf_changed = g_pf_never = 0;
    g_clean_bytes = g_clean_ns = 0;
    g_first_clears = g_first_bytes = 0;
    g_zero_images = g_zero_bytes = g_gathered = g_gathered_bytes = 0;
}
