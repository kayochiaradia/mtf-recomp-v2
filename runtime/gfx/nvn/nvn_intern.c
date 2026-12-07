// Interned descriptions: one id per distinct texture view and sampler state, for the run. doc: docs/dev/reference/nvn-objects.md#descriptors
//
// A descriptor names memory and a format, not an object: the game may initialize a texture again at the same memory
// without registering it again, finalize it, or copy the object, and the descriptor still means the same thing. So a
// descriptor, a render target or a copy names an interned description; the back ends get each one once, when it
// first appears. Reads (nvn_texdesc) take no lock: the pages never move.
#include <stdlib.h>
#include <string.h>

#include "gfx_backend.h"
#include "nvn_obj.h"

typedef struct {
    uint32_t elem;          // bytes of one entry
    PlatMutex lock;
    uint8_t *pages[4096];   // 1024 entries a page
    uint32_t count;
    uint32_t *hash;         // open addressing: id, 0 empty
    uint32_t hash_cap;
} Intern;

static uint64_t fnv(const void *p, uint32_t n) {
    const uint8_t *b = p;
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

static void *entry(Intern *t, uint32_t id) { return t->pages[(id - 1) >> 10] + (size_t)((id - 1) & 1023) * t->elem; }

static void rehash(Intern *t) {
    uint32_t cap = t->hash_cap ? t->hash_cap * 2 : 4096;
    uint32_t *h = calloc(cap, sizeof *h);
    if (!h) rt_fatal("nvn: out of host memory for interned descriptions");
    for (uint32_t id = 1; id <= t->count; id++) {
        uint32_t j = (uint32_t)fnv(entry(t, id), t->elem) & (cap - 1);
        while (h[j]) j = (j + 1) & (cap - 1);
        h[j] = id;
    }
    free(t->hash);
    t->hash = h, t->hash_cap = cap;
}

// The id of e (1..), adding it when new (*fresh set).
static uint32_t intern(Intern *t, const void *e, int *fresh) {
    plat_mutex_lock(&t->lock);
    if ((t->count + 1) * 2 > t->hash_cap) rehash(t);
    uint32_t j = (uint32_t)fnv(e, t->elem) & (t->hash_cap - 1);
    for (; t->hash[j]; j = (j + 1) & (t->hash_cap - 1))
        if (!memcmp(entry(t, t->hash[j]), e, t->elem)) {
            uint32_t id = t->hash[j];
            plat_mutex_unlock(&t->lock);
            *fresh = 0;
            return id;
        }
    uint32_t id = ++t->count;
    if (id > 4096u * 1024u) rt_fatal("nvn: more than %u distinct descriptions", 4096u * 1024u);
    if (!t->pages[(id - 1) >> 10] && !(t->pages[(id - 1) >> 10] = calloc(1024, t->elem)))
        rt_fatal("nvn: out of host memory for interned descriptions");
    memcpy(entry(t, id), e, t->elem);
    t->hash[j] = id;
    plat_mutex_unlock(&t->lock);
    *fresh = 1;
    return id;
}

static Intern g_views = {.elem = sizeof(NvnTexView)};
static Intern g_samplers = {.elem = NVN_SAMPLER_STATE_BYTES};

// The driver's NVNtextureView: a u64 of fields and set-bits (min layer 0-15, layer count 16-31, base level 32-39,
// level count 40-47, target 48-55; set: levels 56, layers 57, format 58, swizzle 59, depth-stencil mode 60, target 61;
// the mode in 62-63), the format at +8, the swizzle bytes at +0xc.
static void apply_view(NvnTexView *v, const uint8_t *view) {
    uint64_t f = 0;
    if (view) memcpy(&f, view, 8);
    v->target = (f >> 61 & 1) ? (int32_t)(f >> 48 & 0xFF) : v->d.target;
    if (f >> 58 & 1) memcpy(&v->format, view + 8, 4);
    else v->format = v->d.format;
    v->ds_mode = (f >> 60 & 1) ? (int32_t)(f >> 62) : v->d.ds_mode;
    for (int i = 0; i < 4; i++) v->swizzle[i] = (f >> 59 & 1) ? view[12 + i] : v->d.swizzle[i];
    v->base_level = (f >> 56 & 1) ? (uint32_t)(f >> 32 & 0xFF) : 0;
    v->num_levels = (f >> 56 & 1) ? (uint32_t)(f >> 40 & 0xFF) : (v->d.levels ? v->d.levels : 1);
    v->min_layer = (f >> 57 & 1) ? (uint32_t)(f & 0xFFFF) : 0;
    v->num_layers = (f >> 57 & 1) ? (uint32_t)(f >> 16 & 0xFFFF) : v->L.layers;
}

uint32_t nvn_texdesc_intern(const NvnTexture *t, const void *view) {
    NvnTexView v;
    memset(&v, 0, sizeof v);
    v.d = t->d, v.L = t->L, v.gpu = t->gpu;
    apply_view(&v, view);
    int fresh;
    uint32_t id = intern(&g_views, &v, &fresh);
    if (fresh) gfx_backend()->texview(id, &v);
    return id;
}

const NvnTexView *nvn_texdesc(uint32_t id) { return id && id <= g_views.count ? entry(&g_views, id) : NULL; }
uint32_t nvn_texdesc_count(void) { return g_views.count; }

uint32_t nvn_samplerdesc_intern(const uint8_t *state) {
    int fresh;
    uint32_t id = intern(&g_samplers, state, &fresh);
    if (fresh) gfx_backend()->sampler(id, state);
    return id;
}

const uint8_t *nvn_samplerdesc(uint32_t id) { return id && id <= g_samplers.count ? entry(&g_samplers, id) : NULL; }
uint32_t nvn_samplerdesc_count(void) { return g_samplers.count; }
